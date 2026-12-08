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
