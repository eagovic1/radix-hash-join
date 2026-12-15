// Verzija 8: radix lanac (v7) paralelizovan OpenMP-om.
//
// Obje faze rade u vise niti:
//   1) particionisi_omp: svaka nit particionise svoj uzastopni komad ulaza,
//      sa svojim histogramom (unrolling po 4 kao particionisi_u4)
//   2) join_particija_lanac_omp: niti uzimaju particije dinamicki, svaka sa
//      svojom LanacTabela
//
// Izlaz particionisanja je bajt po bajt isti kao kod particionisi_u / particionisi_u4,
// a rezultat joina isti kao kod join_particija_lanac (provjerava test_omp.cpp).
//
// Kod mora raditi i sa MSVC-ovim /openmp (OpenMP 2.0): indeks omp for petlje je
// signed (long long), a reduction ide na lokalne varijable, ne na clanove strukture.
#pragma once

#include "radix_join.hpp"

#ifdef _OPENMP
#include <omp.h>
#else
// Bez OpenMP-a (npr. prevodjenje bez -fopenmp) sve radi u jednoj niti.
inline int omp_get_max_threads() { return 1; }
inline int omp_get_num_threads() { return 1; }
inline int omp_get_thread_num() { return 0; }
inline void omp_set_num_threads(int) {}
#endif

// Pokazivac zaokruzen navise na granicu od 64 B (jedna keš linija).
inline size_t* poravnaj_64(size_t* p) {
    return (size_t*)(((uintptr_t)p + 63) & ~(uintptr_t)63);
}

// Paralelno particionisanje u T = omp_get_max_threads() niti.
//
//   - ulaz se dijeli na T uzastopnih komada; nit t obradjuje komad t
//   - svaka nit broji svoj komad u svoj histogram (4 niza brojaca, kao u
//     particionisi_u4), bez atomika i bez dijeljenih brojaca
//   - prefiksni zbir (jedna nit, T * P brojeva) ide po particijama p, pa po nitima t:
//         poz[t][p] = pocetak[p] + zbir hist[t'][p] za t' < t
//     pa svaka nit pise u svoj dio svake particije, bez sudara
//   - svaka nit raspodijeli svoj komad na svoje pozicije
//
// Komadi su uzastopni, a unutar particije nit t pise prije niti t + 1, pa je
// redoslijed redova isti kao kod sekvencijalnog particionisanja.
//
// False sharing: red od P brojaca jedne niti je zaokruzen na visekratnik od
// 8 size_t (64 B) i poravnat na 64 B, pa dvije niti nikad ne pisu u istu keš liniju.
RJ_NOINLINE inline void particionisi_omp(const std::vector<Red>& ulaz, int B, Particije& izlaz) {
    const size_t P = size_t(1) << B;
    const uint32_t maska = (uint32_t)P - 1;
    const size_t n = ulaz.size();
    const Red* in = ulaz.data();
    const int T = omp_get_max_threads();
    const size_t korak = (P + 7) & ~size_t(7);  // brojaca po niti, visekratnik od 8

    std::vector<size_t> hist_mem((size_t)T * korak + 8);
    size_t* hist = poravnaj_64(hist_mem.data());

    izlaz.pocetak.assign(P + 1, 0);
    izlaz.redovi.resize(n);
    Red* out = izlaz.redovi.data();
    size_t* pocetak = izlaz.pocetak.data();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();  // moze biti manje od T
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        size_t* moj = hist + (size_t)t * korak;

        // 1) histogram svog komada, 4 odvojena niza brojaca
        {
            std::vector<size_t> h(4 * P, 0);
            size_t *h0 = &h[0], *h1 = &h[P], *h2 = &h[2 * P], *h3 = &h[3 * P];
            size_t i = od;
            for (; i + 4 <= doo; i += 4) {
                h0[in[i].key & maska]++;
                h1[in[i + 1].key & maska]++;
                h2[in[i + 2].key & maska]++;
                h3[in[i + 3].key & maska]++;
            }
            for (; i < doo; ++i) h0[in[i].key & maska]++;
            for (size_t p = 0; p < P; ++p) moj[p] = h0[p] + h1[p] + h2[p] + h3[p];
        }

#pragma omp barrier

        // 2) prefiksni zbir: po particijama, pa po nitima. hist postaje niz pozicija.
#pragma omp single
        {
            size_t acc = 0;
            for (size_t p = 0; p < P; ++p) {
                pocetak[p] = acc;
                for (int tt = 0; tt < nt; ++tt) {
                    size_t& c = hist[(size_t)tt * korak + p];
                    const size_t broj = c;
                    c = acc;
                    acc += broj;
                }
            }
            pocetak[P] = acc;
        }  // implicitni barrier: sve niti cekaju dok prefiks nije gotov

        // 3) raspodjela svog komada na svoje pozicije, unrolling po 4
        size_t* poz = moj;
        size_t i = od;
        for (; i + 4 <= doo; i += 4) {
            const Red r0 = in[i], r1 = in[i + 1], r2 = in[i + 2], r3 = in[i + 3];
            const uint32_t p0 = r0.key & maska, p1 = r1.key & maska,
                           p2 = r2.key & maska, p3 = r3.key & maska;
            out[poz[p0]++] = r0;
            out[poz[p1]++] = r1;
            out[poz[p2]++] = r2;
            out[poz[p3]++] = r3;
        }
        for (; i < doo; ++i) out[poz[in[i].key & maska]++] = in[i];
    }
}

// Paralelni join po particijama: niti uzimaju particije dinamicki (velicine
// particija se razlikuju), svaka nit ima svoju LanacTabela.
// broj_redova i checksum su uint64 zbirovi, pa redoslijed niti ne mijenja rezultat.
RJ_NOINLINE inline Rezultat join_particija_lanac_omp(const Particije& R, const Particije& S, int B) {
    const long long P = (long long)R.pocetak.size() - 1;
    uint64_t broj_redova = 0, checksum = 0;

#pragma omp parallel reduction(+ : broj_redova, checksum)
    {
        LanacTabela tabela;
#pragma omp for schedule(dynamic)
        for (long long p = 0; p < P; ++p) {
            tabela.napravi(R.redovi.data() + R.pocetak[p], R.pocetak[p + 1] - R.pocetak[p], B);
            for (size_t i = S.pocetak[p]; i < S.pocetak[p + 1]; ++i) {
                const Red& s = S.redovi[i];
                tabela.za_svaki(s.key, [&](const Red& r) {
                    broj_redova++;
                    checksum += (uint64_t)r.payload + s.payload;
                });
            }
        }
    }

    Rezultat rez;
    rez.broj_redova = broj_redova;
    rez.checksum = checksum;
    return rez;
}

// ---------------------------------------------------------------------------
// Verzija 9: verzija 8 + SIMD racunanje particija i hasha (#pragma omp simd).
//
// Histogram, scatter i ubacivanje u lanac se ne mogu direktno vektorizovati:
// vise redova moze ici u isti brojac ili bucket (konflikt). Zato se svaka takva
// petlja dijeli na dva dijela, po blokovima od SIMD_BLOK redova:
//   1) SIMD petlja: za cijeli blok izracunaj particiju / bucket u mali lokalni niz
//      (nezavisno za svaki red, pa se moze vektorizovati)
//   2) obicna petlja: koristi izracunate vrijednosti (brojanje, upis, lanac, probe)
// ---------------------------------------------------------------------------

constexpr int SIMD_BLOK = 256;

// #pragma omp simd kao makro. MSVC ga prihvata samo uz /openmp:experimental, a sa
// obicnim /openmp (v8, isti fajl) javlja gresku C7660. Zato build.bat za v9 dodaje
// /DRJ_OMP_SIMD; bez toga je kod MSVC-a petlja obicna. GCC ga uvijek prihvata.
#if defined(_MSC_VER) && !defined(__clang__)
#ifdef RJ_OMP_SIMD
#define OMP_SIMD __pragma(omp simd)
#else
#define OMP_SIMD
#endif
#else
#define OMP_SIMD _Pragma("omp simd")
#endif

// Particije bloka redova: dio[j] = in[j].key & maska.
// Indeks je int, jer MSVC-ov omp simd (/openmp:experimental) trazi signed indeks.
inline void particije_bloka(const Red* in, int m, uint32_t maska, uint32_t* dio) {
OMP_SIMD
    for (int j = 0; j < m; ++j) dio[j] = in[j].key & maska;
}

// Bucketi bloka kljuceva, isti hash kao LanacTabela::bucket:
//   (uint64_t)(key >> pomak) * 2654435761 & maska
// maska < 2^32, a donjih 32 bita 64-bitnog proizvoda su isti kao 32-bitni proizvod,
// pa se racuna 32-bitnim mnozenjem, koje SSE4.1/AVX2 imaju (pmulld), a 64-bitno nemaju.
inline void bucketi_bloka(const Red* in, int m, int pomak, uint32_t maska, uint32_t* b) {
OMP_SIMD
    for (int j = 0; j < m; ++j) b[j] = (in[j].key >> pomak) * 2654435761u & maska;
}

// Kao LanacTabela (isti raspored i isti hash, pa isti lanci), ali build i probe
// racunaju buckete po blokovima, SIMD petljom.
class LanacTabelaSimd {
public:
    void napravi(const Red* redovi, size_t n, int pomak) {
        _redovi = redovi;
        _pomak = pomak;
        size_t broj_bucketa = 1;
        while (broj_bucketa < n) broj_bucketa *= 2;
        _maska = (uint32_t)(broj_bucketa - 1);
        _prvi.assign(broj_bucketa, PRAZNO);
        _sljedeci.resize(n);

        uint32_t b[SIMD_BLOK];
        for (size_t i0 = 0; i0 < n; i0 += SIMD_BLOK) {
            const int m = (int)std::min<size_t>(SIMD_BLOK, n - i0);
            bucketi_bloka(redovi + i0, m, _pomak, _maska, b);
            for (int j = 0; j < m; ++j) {
                const uint32_t i = (uint32_t)(i0 + j);
                _sljedeci[i] = _prvi[b[j]];
                _prvi[b[j]] = i;
            }
        }
    }

    // PROBE za blok redova s[0..m-1]: f(r, s[j]) za svaki par sa istim kljucem,
    // istim redoslijedom kao LanacTabela::za_svaki red po red.
    template <class F>
    void za_svaki_blok(const Red* s, int m, F f) const {
        if (_prvi.empty()) return;
        uint32_t b[SIMD_BLOK];
        bucketi_bloka(s, m, _pomak, _maska, b);
        for (int j = 0; j < m; ++j)
            for (uint32_t i = _prvi[b[j]]; i != PRAZNO; i = _sljedeci[i])
                if (_redovi[i].key == s[j].key)
                    f(_redovi[i], s[j]);
    }

private:
    static constexpr uint32_t PRAZNO = UINT32_MAX;
    const Red* _redovi = nullptr;
    int _pomak = 0;
    uint32_t _maska = 0;
    std::vector<uint32_t> _prvi;
    std::vector<uint32_t> _sljedeci;
};

// Kao particionisi_omp, ali particije svakog bloka racuna SIMD petlja,
// a histogram i raspodjela samo koriste izracunate brojeve.
// Izlaz je bajt po bajt isti kao kod particionisi_u.
RJ_NOINLINE inline void particionisi_omp_simd(const std::vector<Red>& ulaz, int B, Particije& izlaz) {
    const size_t P = size_t(1) << B;
    const uint32_t maska = (uint32_t)P - 1;
    const size_t n = ulaz.size();
    const Red* in = ulaz.data();
    const int T = omp_get_max_threads();
    const size_t korak = (P + 7) & ~size_t(7);

    std::vector<size_t> hist_mem((size_t)T * korak + 8);
    size_t* hist = poravnaj_64(hist_mem.data());

    izlaz.pocetak.assign(P + 1, 0);
    izlaz.redovi.resize(n);
    Red* out = izlaz.redovi.data();
    size_t* pocetak = izlaz.pocetak.data();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        size_t* moj = hist + (size_t)t * korak;
        uint32_t dio[SIMD_BLOK];

        // 1) histogram: particije bloka SIMD-om, brojanje u 4 niza brojaca
        {
            std::vector<size_t> h(4 * P, 0);
            size_t *h0 = &h[0], *h1 = &h[P], *h2 = &h[2 * P], *h3 = &h[3 * P];
            for (size_t i0 = od; i0 < doo; i0 += SIMD_BLOK) {
                const int m = (int)std::min<size_t>(SIMD_BLOK, doo - i0);
                particije_bloka(in + i0, m, maska, dio);
                int j = 0;
                for (; j + 4 <= m; j += 4) {
                    h0[dio[j]]++;
                    h1[dio[j + 1]]++;
                    h2[dio[j + 2]]++;
                    h3[dio[j + 3]]++;
                }
                for (; j < m; ++j) h0[dio[j]]++;
            }
            for (size_t p = 0; p < P; ++p) moj[p] = h0[p] + h1[p] + h2[p] + h3[p];
        }

#pragma omp barrier

        // 2) prefiksni zbir, isto kao u particionisi_omp
#pragma omp single
        {
            size_t acc = 0;
            for (size_t p = 0; p < P; ++p) {
                pocetak[p] = acc;
                for (int tt = 0; tt < nt; ++tt) {
                    size_t& c = hist[(size_t)tt * korak + p];
                    const size_t broj = c;
                    c = acc;
                    acc += broj;
                }
            }
            pocetak[P] = acc;
        }

        // 3) raspodjela: particije bloka SIMD-om, pa upisi
        size_t* poz = moj;
        for (size_t i0 = od; i0 < doo; i0 += SIMD_BLOK) {
            const int m = (int)std::min<size_t>(SIMD_BLOK, doo - i0);
            const Red* blok = in + i0;
            particije_bloka(blok, m, maska, dio);
            int j = 0;
            for (; j + 4 <= m; j += 4) {
                out[poz[dio[j]]++] = blok[j];
                out[poz[dio[j + 1]]++] = blok[j + 1];
                out[poz[dio[j + 2]]++] = blok[j + 2];
                out[poz[dio[j + 3]]++] = blok[j + 3];
            }
            for (; j < m; ++j) out[poz[dio[j]]++] = blok[j];
        }
    }
}

// Kao join_particija_lanac_omp, ali sa LanacTabelaSimd i probe-om po blokovima.
RJ_NOINLINE inline Rezultat join_particija_lanac_omp_simd(const Particije& R, const Particije& S, int B) {
    const long long P = (long long)R.pocetak.size() - 1;
    uint64_t broj_redova = 0, checksum = 0;

#pragma omp parallel reduction(+ : broj_redova, checksum)
    {
        LanacTabelaSimd tabela;
#pragma omp for schedule(dynamic)
        for (long long p = 0; p < P; ++p) {
            tabela.napravi(R.redovi.data() + R.pocetak[p], R.pocetak[p + 1] - R.pocetak[p], B);
            for (size_t i0 = S.pocetak[p]; i0 < S.pocetak[p + 1]; i0 += SIMD_BLOK) {
                const int m = (int)std::min<size_t>(SIMD_BLOK, S.pocetak[p + 1] - i0);
                tabela.za_svaki_blok(S.redovi.data() + i0, m, [&](const Red& r, const Red& s) {
                    broj_redova++;
                    checksum += (uint64_t)r.payload + s.payload;
                });
            }
        }
    }

    Rezultat rez;
    rez.broj_redova = broj_redova;
    rez.checksum = checksum;
    return rez;
}

// ---------------------------------------------------------------------------
// Verzije 10 i 11: kao 8 i 9, ali particionisanje kao u verziji 5 (particionisi_u),
// bez unrollinga: jedan niz brojaca po niti i raspodjela red po red.
//
// Sekvencijalno je unrolling (v7) ~2% brzi od v5. U vise niti je particionisanje
// ograniceno propusnoscu memorije, pa ove verzije provjeravaju da li unrolling
// tada jos nesto donosi. Join po particijama je isti kao u v8 (v10) i v9 (v11).
// ---------------------------------------------------------------------------

// Verzija 10: kao particionisi_omp, ali bez unrollinga.
// Izlaz je bajt po bajt isti kao kod particionisi_u.
RJ_NOINLINE inline void particionisi_pool_omp(const std::vector<Red>& ulaz, int B, Particije& izlaz) {
    const size_t P = size_t(1) << B;
    const uint32_t maska = (uint32_t)P - 1;
    const size_t n = ulaz.size();
    const Red* in = ulaz.data();
    const int T = omp_get_max_threads();
    const size_t korak = (P + 7) & ~size_t(7);

    std::vector<size_t> hist_mem((size_t)T * korak + 8);
    size_t* hist = poravnaj_64(hist_mem.data());

    izlaz.pocetak.assign(P + 1, 0);
    izlaz.redovi.resize(n);
    Red* out = izlaz.redovi.data();
    size_t* pocetak = izlaz.pocetak.data();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        size_t* moj = hist + (size_t)t * korak;

        // 1) histogram svog komada, jedan niz brojaca (red je poravnat na 64 B)
        for (size_t p = 0; p < P; ++p) moj[p] = 0;
        for (size_t i = od; i < doo; ++i) moj[particija(in[i].key, maska)]++;

#pragma omp barrier

        // 2) prefiksni zbir, isto kao u particionisi_omp
#pragma omp single
        {
            size_t acc = 0;
            for (size_t p = 0; p < P; ++p) {
                pocetak[p] = acc;
                for (int tt = 0; tt < nt; ++tt) {
                    size_t& c = hist[(size_t)tt * korak + p];
                    const size_t broj = c;
                    c = acc;
                    acc += broj;
                }
            }
            pocetak[P] = acc;
        }

        // 3) raspodjela red po red
        size_t* poz = moj;
        for (size_t i = od; i < doo; ++i) out[poz[particija(in[i].key, maska)]++] = in[i];
    }
}

// Verzija 11: kao particionisi_pool_omp, ali particije svakog bloka racuna SIMD
// petlja (kao u particionisi_omp_simd), a brojanje i raspodjela idu red po red.
// Izlaz je bajt po bajt isti kao kod particionisi_u.
RJ_NOINLINE inline void particionisi_pool_omp_simd(const std::vector<Red>& ulaz, int B, Particije& izlaz) {
    const size_t P = size_t(1) << B;
    const uint32_t maska = (uint32_t)P - 1;
    const size_t n = ulaz.size();
    const Red* in = ulaz.data();
    const int T = omp_get_max_threads();
    const size_t korak = (P + 7) & ~size_t(7);

    std::vector<size_t> hist_mem((size_t)T * korak + 8);
    size_t* hist = poravnaj_64(hist_mem.data());

    izlaz.pocetak.assign(P + 1, 0);
    izlaz.redovi.resize(n);
    Red* out = izlaz.redovi.data();
    size_t* pocetak = izlaz.pocetak.data();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        size_t* moj = hist + (size_t)t * korak;
        uint32_t dio[SIMD_BLOK];

        // 1) histogram: particije bloka SIMD-om, brojanje u jedan niz brojaca
        for (size_t p = 0; p < P; ++p) moj[p] = 0;
        for (size_t i0 = od; i0 < doo; i0 += SIMD_BLOK) {
            const int m = (int)std::min<size_t>(SIMD_BLOK, doo - i0);
            particije_bloka(in + i0, m, maska, dio);
            for (int j = 0; j < m; ++j) moj[dio[j]]++;
        }

#pragma omp barrier

        // 2) prefiksni zbir, isto kao u particionisi_omp
#pragma omp single
        {
            size_t acc = 0;
            for (size_t p = 0; p < P; ++p) {
                pocetak[p] = acc;
                for (int tt = 0; tt < nt; ++tt) {
                    size_t& c = hist[(size_t)tt * korak + p];
                    const size_t broj = c;
                    c = acc;
                    acc += broj;
                }
            }
            pocetak[P] = acc;
        }

        // 3) raspodjela: particije bloka SIMD-om, pa upisi red po red
        size_t* poz = moj;
        for (size_t i0 = od; i0 < doo; i0 += SIMD_BLOK) {
            const int m = (int)std::min<size_t>(SIMD_BLOK, doo - i0);
            const Red* blok = in + i0;
            particije_bloka(blok, m, maska, dio);
            for (int j = 0; j < m; ++j) out[poz[dio[j]]++] = blok[j];
        }
    }
}
