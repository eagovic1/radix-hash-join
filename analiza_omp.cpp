// Mjerenja za analizu paralelizacije verzije 5 (v5-omp, radix_omp.hpp), vidi ANALIZA_OMP.md
// i RASPORED_OMP.md.
//
//   analiza_omp.exe test                 provjera ispravnosti svih varijanti iz ovog fajla
//   analiza_omp.exe faze [krugova]       v5 i v5-omp po fazama za 1..16 niti (Amdahl)
//   analiza_omp.exe propusnost [krugova] propusnost RAM-a i skaliranje racunanja (gornje granice)
//   analiza_omp.exe takt [krugova]       takt procesora po broju aktivnih niti
//   analiza_omp.exe region [krugova]     cijena paralelne regije, barriera i single
//   analiza_omp.exe zamke [krugova]      zamke iz vjezbe: atomic, false sharing, nova memorija
//   analiza_omp.exe raspored [krugova]   static / dynamic / guided za join i particionisanje
//   analiza_omp.exe raspored_part [krugova]  samo particionisanje, redoslijed varijanti se mijenja po krugu
//
// Ispis je CSV: mod,krug,niti,podaci,varijanta,metrika,vrijednost (vremena u ms).
// Konfiguracije se u svakom krugu smjenjuju (naizmjenicno mjerenje), pa spora promjena
// stanja racunara (temperatura, takt) pogadja sve podjednako.
//
// GCC:  g++ -O2 -std=c++17 -fopenmp -static analiza_omp.cpp -o bin/gcc/analiza_omp.exe
// MSVC: cl /nologo /O2 /EHsc /std:c++17 /openmp analiza_omp.cpp /Fo:bin\obj\ /Fe:bin\analiza_omp.exe
#include "radix_omp.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#ifndef _OPENMP
#error "analiza_omp.cpp se prevodi sa OpenMP-om (-fopenmp ili /openmp)"
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define RJ_PRAGMA(x) __pragma(x)
#else
#define RJ_PRAGMA(x) _Pragma(#x)
#endif

static const size_t N_R = 1'000'000, N_S = 10'000'000;
static const int B = 8;
static const int MAKS_NITI = 64;

// ---------------------------------------------------------------------------
// Pomocno
// ---------------------------------------------------------------------------

// steady_clock, a ne omp_get_wtime: GCC-ov libgomp na Windowsu ima rezoluciju omp_get_wtime
// oko 1 ms (izmjereno), sto je premalo za faze od nekoliko ms. steady_clock je na Windowsu
// QueryPerformanceCounter (100 ns).
static double sad() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Medijana k poziva f, u ms.
template <class F>
static double medijana_ms(F f, int k) {
    std::vector<double> t;
    for (int i = 0; i < k; ++i) {
        const double t0 = sad();
        f();
        t.push_back((sad() - t0) * 1e3);
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
}

static void ispisi(const char* mod, int krug, int niti, const char* podaci, const std::string& varijanta,
                   const char* metrika, double v) {
    std::printf("%s,%d,%d,%s,%s,%s,%.4f\n", mod, krug, niti, podaci, varijanta.c_str(), metrika, v);
}

static void provjeri(bool uslov, const char* poruka) {
    if (!uslov) {
        std::fprintf(stderr, "GRESKA: %s\n", poruka);
        std::exit(1);
    }
}

static bool iste_particije(const Particije& a, const Particije& b) {
    return a.pocetak == b.pocetak && a.redovi.size() == b.redovi.size() &&
           std::memcmp(a.redovi.data(), b.redovi.data(), a.redovi.size() * sizeof(Red)) == 0;
}

// Vrijeme po niti, svaka u svojoj keš liniji.
struct alignas(64) VrijemeNiti {
    double a = 0, b = 0, c = 0, d = 0;
};

// Podaci: R i S kao u svim programima (common.hpp), i S_kos sa neravnomjernim particijama:
// pola redova S ide u particije 0..15 (od 256), pa je svaka od njih ~17x veca od ostalih.
static std::vector<Red> R, S, S_kos;
static Rezultat ocekivano, ocekivano_kos;

static void pripremi_podatke() {
    generisi(N_R, N_S, R, S);
    ocekivano = ocekivani_rezultat(S);
    std::mt19937 rng(7);
    std::uniform_int_distribution<uint32_t> kljuc(0, (uint32_t)N_R - 1);
    S_kos.resize(N_S);
    for (size_t i = 0; i < N_S; ++i) {
        uint32_t k = kljuc(rng);
        if (rng() & 1) k = (k & ~255u) | (k & 15u);  // particija 0..15, kljuc ostaje < N_R
        S_kos[i] = {k, (uint32_t)i};
    }
    ocekivano_kos = ocekivani_rezultat(S_kos);
}

// ---------------------------------------------------------------------------
// 1) v5-omp sa mjerenjem faza (kopija particionisi_pool_omp i join_particija_lanac_omp
//    sa vremenskim oznakama; algoritam je isti)
// ---------------------------------------------------------------------------

struct FazePart {
    double ukupno, prije_regije, hist_max, hist_avg, prefiks, scatter_max, scatter_avg;
};

static FazePart particionisi_pool_omp_faze(const std::vector<Red>& ulaz, int B_, Particije& izlaz) {
    const double t0 = sad();
    const size_t P = size_t(1) << B_;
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

    VrijemeNiti vr[MAKS_NITI];
    double prefiks_ms = 0;
    int nt_stvarno = 1;
    const double t_prije = sad();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();
        const double ta = sad();
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        size_t* moj = hist + (size_t)t * korak;

        for (size_t p = 0; p < P; ++p) moj[p] = 0;
        for (size_t i = od; i < doo; ++i) moj[particija(in[i].key, maska)]++;
        const double tb = sad();

#pragma omp barrier

#pragma omp single
        {
            const double ts = sad();
            nt_stvarno = nt;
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
            prefiks_ms = (sad() - ts) * 1e3;
        }

        const double tc = sad();
        size_t* poz = moj;
        for (size_t i = od; i < doo; ++i) out[poz[particija(in[i].key, maska)]++] = in[i];
        const double td = sad();
        vr[t].a = ta; vr[t].b = tb; vr[t].c = tc; vr[t].d = td;
    }
    const double t1 = sad();

    FazePart f{};
    f.ukupno = (t1 - t0) * 1e3;
    f.prije_regije = (t_prije - t0) * 1e3;
    f.prefiks = prefiks_ms;
    for (int t = 0; t < nt_stvarno; ++t) {
        const double h = (vr[t].b - vr[t].a) * 1e3, s = (vr[t].d - vr[t].c) * 1e3;
        f.hist_max = std::max(f.hist_max, h);
        f.scatter_max = std::max(f.scatter_max, s);
        f.hist_avg += h / nt_stvarno;
        f.scatter_avg += s / nt_stvarno;
    }
    return f;
}

struct FazeJoin {
    double ukupno, nit_max, nit_avg;
};

// Join po particijama sa zadatim rasporedom; nit_ms[t] = koliko je nit t radila
// (od ulaska u petlju do svog kraja, bez cekanja na kraju regije).
#define DEF_JOIN(ime, ...)                                                                        \
    RJ_NOINLINE static Rezultat ime(const Particije& Rp, const Particije& Sp, int B_,             \
                                    VrijemeNiti* vr) {                                            \
        const long long P = (long long)Rp.pocetak.size() - 1;                                     \
        uint64_t broj_redova = 0, checksum = 0;                                                   \
        RJ_PRAGMA(omp parallel reduction(+ : broj_redova, checksum))                              \
        {                                                                                         \
            LanacTabela tabela;                                                                   \
            const double ta = sad();                                                              \
            RJ_PRAGMA(omp for schedule(__VA_ARGS__) nowait)                                       \
            for (long long p = 0; p < P; ++p) {                                                   \
                tabela.napravi(Rp.redovi.data() + Rp.pocetak[p], Rp.pocetak[p + 1] - Rp.pocetak[p], \
                               B_);                                                               \
                for (size_t i = Sp.pocetak[p]; i < Sp.pocetak[p + 1]; ++i) {                      \
                    const Red& s = Sp.redovi[i];                                                  \
                    tabela.za_svaki(s.key, [&](const Red& r) {                                    \
                        broj_redova++;                                                            \
                        checksum += (uint64_t)r.payload + s.payload;                              \
                    });                                                                           \
                }                                                                                 \
            }                                                                                     \
            if (vr) {                                                                             \
                vr[omp_get_thread_num()].a = (sad() - ta) * 1e3;                                  \
                vr[omp_get_thread_num()].b = 1;                                                   \
            }                                                                                     \
        }                                                                                         \
        Rezultat rez;                                                                             \
        rez.broj_redova = broj_redova;                                                            \
        rez.checksum = checksum;                                                                  \
        return rez;                                                                               \
    }

DEF_JOIN(join_static, static)
DEF_JOIN(join_static_1, static, 1)
DEF_JOIN(join_dynamic_1, dynamic, 1)
DEF_JOIN(join_dynamic_2, dynamic, 2)
DEF_JOIN(join_dynamic_4, dynamic, 4)
DEF_JOIN(join_dynamic_8, dynamic, 8)
DEF_JOIN(join_dynamic_16, dynamic, 16)
DEF_JOIN(join_dynamic_32, dynamic, 32)
DEF_JOIN(join_guided, guided)
DEF_JOIN(join_guided_4, guided, 4)

using JoinFn = Rezultat (*)(const Particije&, const Particije&, int, VrijemeNiti*);
struct JoinRaspored {
    const char* ime;
    JoinFn f;
};
static const JoinRaspored JOIN_RASPOREDI[] = {
    {"static", join_static},         {"static_1", join_static_1},   {"dynamic_1", join_dynamic_1},
    {"dynamic_2", join_dynamic_2},   {"dynamic_4", join_dynamic_4}, {"dynamic_8", join_dynamic_8},
    {"dynamic_16", join_dynamic_16}, {"dynamic_32", join_dynamic_32}, {"guided", join_guided},
    {"guided_4", join_guided_4},
};

static FazeJoin join_faze(JoinFn f, const Particije& Rp, const Particije& Sp, const Rezultat& ok) {
    VrijemeNiti vr[MAKS_NITI];
    const double t0 = sad();
    const Rezultat rez = f(Rp, Sp, B, vr);
    FazeJoin j{};
    j.ukupno = (sad() - t0) * 1e3;
    provjeri(isti(rez, ok), "pogresan rezultat joina");
    int nt = 0;
    for (int t = 0; t < MAKS_NITI; ++t)
        if (vr[t].b == 1) {
            ++nt;
            j.nit_max = std::max(j.nit_max, vr[t].a);
            j.nit_avg += vr[t].a;
        }
    j.nit_avg /= std::max(nt, 1);
    return j;
}

// ---------------------------------------------------------------------------
// 2) Particionisanje po blokovima, sa zadatim rasporedom.
//    Ulaz se dijeli na BLOKOVA jednakih blokova (ne na T komada), svaki blok ima svoj
//    histogram, pa bilo koja nit moze obraditi bilo koji blok, u bilo kojem redoslijedu.
//    Prefiks ide po particijama pa po blokovima, pa je izlaz isti kao kod particionisi_u.
// ---------------------------------------------------------------------------

static const long long BLOKOVA = 256;

#define DEF_PART(ime, ...)                                                                         \
    RJ_NOINLINE static void ime(const std::vector<Red>& ulaz, int B_, Particije& izlaz,            \
                                std::vector<size_t>& hb_mem) {                                     \
        const size_t P = size_t(1) << B_;                                                          \
        const uint32_t maska = (uint32_t)P - 1;                                                    \
        const size_t n = ulaz.size();                                                              \
        const Red* in = ulaz.data();                                                               \
        const size_t korak = (P + 7) & ~size_t(7);                                                 \
        hb_mem.resize((size_t)BLOKOVA * korak + 8);                                                \
        size_t* hb = poravnaj_64(hb_mem.data());                                                   \
        izlaz.pocetak.assign(P + 1, 0);                                                            \
        izlaz.redovi.resize(n);                                                                    \
        Red* out = izlaz.redovi.data();                                                            \
        size_t* pocetak = izlaz.pocetak.data();                                                    \
        RJ_PRAGMA(omp parallel)                                                                    \
        {                                                                                          \
            RJ_PRAGMA(omp for schedule(__VA_ARGS__))                                               \
            for (long long c = 0; c < BLOKOVA; ++c) {                                              \
                size_t* h = hb + (size_t)c * korak;                                                \
                for (size_t p = 0; p < P; ++p) h[p] = 0;                                           \
                const size_t od = n * (size_t)c / BLOKOVA, doo = n * (size_t)(c + 1) / BLOKOVA;    \
                for (size_t i = od; i < doo; ++i) h[particija(in[i].key, maska)]++;                \
            }                                                                                      \
            RJ_PRAGMA(omp single)                                                                  \
            {                                                                                      \
                size_t acc = 0;                                                                    \
                for (size_t p = 0; p < P; ++p) {                                                   \
                    pocetak[p] = acc;                                                              \
                    for (long long c = 0; c < BLOKOVA; ++c) {                                      \
                        size_t& x = hb[(size_t)c * korak + p];                                     \
                        const size_t broj = x;                                                     \
                        x = acc;                                                                   \
                        acc += broj;                                                               \
                    }                                                                              \
                }                                                                                  \
                pocetak[P] = acc;                                                                  \
            }                                                                                      \
            RJ_PRAGMA(omp for schedule(__VA_ARGS__))                                               \
            for (long long c = 0; c < BLOKOVA; ++c) {                                              \
                size_t* poz = hb + (size_t)c * korak;                                              \
                const size_t od = n * (size_t)c / BLOKOVA, doo = n * (size_t)(c + 1) / BLOKOVA;    \
                for (size_t i = od; i < doo; ++i) out[poz[particija(in[i].key, maska)]++] = in[i]; \
            }                                                                                      \
        }                                                                                          \
    }

DEF_PART(part_static, static)
DEF_PART(part_static_1, static, 1)
DEF_PART(part_dynamic_1, dynamic, 1)
DEF_PART(part_dynamic_4, dynamic, 4)
DEF_PART(part_dynamic_16, dynamic, 16)
DEF_PART(part_guided, guided)

using PartFn = void (*)(const std::vector<Red>&, int, Particije&, std::vector<size_t>&);
static void part_rucno(const std::vector<Red>& ulaz, int B_, Particije& izlaz, std::vector<size_t>&) {
    particionisi_pool_omp(ulaz, B_, izlaz);  // v5-omp: T uzastopnih komada, po jedan za svaku nit
}
struct PartRaspored {
    const char* ime;
    PartFn f;
};
static const PartRaspored PART_RASPOREDI[] = {
    {"rucno_v5omp", part_rucno},     {"static", part_static},       {"static_1", part_static_1},
    {"dynamic_1", part_dynamic_1},   {"dynamic_4", part_dynamic_4}, {"dynamic_16", part_dynamic_16},
    {"guided", part_guided},
};

// ---------------------------------------------------------------------------
// 3) Zamke iz vjezbe, kao namjerno losije varijante v5-omp
// ---------------------------------------------------------------------------

// v5-omp particionisanje u zadati niz (out), da se moze porediti pool i nova memorija.
// lazni_hist = true: brojaci niti su isprepleteni (hist[p * nt + t]), pa brojaci razlicitih
// niti dijele keš linije (false sharing), kao CompactCounter u primjeru 15 vjezbe.
static void v5omp_u_niz(const std::vector<Red>& ulaz, int B_, Red* out, std::vector<size_t>& pocetak_v,
                        bool lazni_hist) {
    const size_t P = size_t(1) << B_;
    const uint32_t maska = (uint32_t)P - 1;
    const size_t n = ulaz.size();
    const Red* in = ulaz.data();
    const int T = omp_get_max_threads();
    const size_t korak = (P + 7) & ~size_t(7);
    std::vector<size_t> hist_mem((size_t)T * korak + 8);
    size_t* hist = poravnaj_64(hist_mem.data());
    pocetak_v.assign(P + 1, 0);
    size_t* pocetak = pocetak_v.data();

#pragma omp parallel num_threads(T)
    {
        const int t = omp_get_thread_num();
        const int nt = omp_get_num_threads();
        const size_t od = n * (size_t)t / (size_t)nt;
        const size_t doo = n * (size_t)(t + 1) / (size_t)nt;
        // indeks brojaca particije p za ovu nit
        const size_t baza = lazni_hist ? (size_t)t : (size_t)t * korak;
        const size_t skok = lazni_hist ? (size_t)nt : 1;
        size_t* h = hist + baza;

        for (size_t p = 0; p < P; ++p) h[p * skok] = 0;
        for (size_t i = od; i < doo; ++i) h[particija(in[i].key, maska) * skok]++;

#pragma omp barrier
#pragma omp single
        {
            size_t acc = 0;
            for (size_t p = 0; p < P; ++p) {
                pocetak[p] = acc;
                for (int tt = 0; tt < nt; ++tt) {
                    size_t& c = lazni_hist ? hist[p * nt + tt] : hist[(size_t)tt * korak + p];
                    const size_t broj = c;
                    c = acc;
                    acc += broj;
                }
            }
            pocetak[P] = acc;
        }
        for (size_t i = od; i < doo; ++i) out[h[particija(in[i].key, maska) * skok]++] = in[i];
    }
}

// Zajednicki histogram i zajednicke pozicije sa atomic operacijama (umjesto histograma
// po niti). Ispravno, ali sve niti mijenjaju istih P brojaca. Redoslijed redova unutar
// particije zavisi od niti, pa se provjerava samo rezultat joina.
static void part_atomic(const std::vector<Red>& ulaz, int B_, Particije& izlaz) {
    const size_t P = size_t(1) << B_;
    const uint32_t maska = (uint32_t)P - 1;
    const long long n = (long long)ulaz.size();
    const Red* in = ulaz.data();
    std::unique_ptr<std::atomic<size_t>[]> broj(new std::atomic<size_t>[P]);
    for (size_t p = 0; p < P; ++p) broj[p].store(0, std::memory_order_relaxed);
    izlaz.pocetak.assign(P + 1, 0);
    izlaz.redovi.resize((size_t)n);
    Red* out = izlaz.redovi.data();

#pragma omp parallel for schedule(static)
    for (long long i = 0; i < n; ++i) broj[particija(in[i].key, maska)].fetch_add(1, std::memory_order_relaxed);

    for (size_t p = 0; p < P; ++p) {
        izlaz.pocetak[p + 1] = izlaz.pocetak[p] + broj[p].load();
        broj[p].store(izlaz.pocetak[p], std::memory_order_relaxed);  // broj postaje pozicija
    }

#pragma omp parallel for schedule(static)
    for (long long i = 0; i < n; ++i)
        out[broj[particija(in[i].key, maska)].fetch_add(1, std::memory_order_relaxed)] = in[i];
}

// Join sa zajednickim brojacima i #pragma omp atomic (umjesto reduction), primjer 6 vjezbe.
static Rezultat join_atomic(const Particije& Rp, const Particije& Sp, int B_) {
    const long long P = (long long)Rp.pocetak.size() - 1;
    uint64_t broj_redova = 0, checksum = 0;
#pragma omp parallel
    {
        LanacTabela tabela;
#pragma omp for schedule(dynamic)
        for (long long p = 0; p < P; ++p) {
            tabela.napravi(Rp.redovi.data() + Rp.pocetak[p], Rp.pocetak[p + 1] - Rp.pocetak[p], B_);
            for (size_t i = Sp.pocetak[p]; i < Sp.pocetak[p + 1]; ++i) {
                const Red& s = Sp.redovi[i];
                tabela.za_svaki(s.key, [&](const Red& r) {
                    const uint64_t c = (uint64_t)r.payload + s.payload;
#pragma omp atomic
                    broj_redova += 1;
#pragma omp atomic
                    checksum += c;
                });
            }
        }
    }
    Rezultat rez;
    rez.broj_redova = broj_redova;
    rez.checksum = checksum;
    return rez;
}

// Join sa brojacima po niti u memoriji (std::atomic relaxed, kao u primjeru 15 vjezbe).
// Brojac je Brojac (susjedni, false sharing) ili BrojacPoravnat (svaki u svojoj liniji).
struct Brojaci {
    std::atomic<uint64_t> broj{0}, suma{0};
};
struct alignas(64) BrojaciPoravnati {
    std::atomic<uint64_t> broj{0}, suma{0};
};

template <class Br>
static Rezultat join_brojaci_po_niti(const Particije& Rp, const Particije& Sp, int B_) {
    const long long P = (long long)Rp.pocetak.size() - 1;
    std::unique_ptr<Br[]> br(new Br[MAKS_NITI]);
#pragma omp parallel
    {
        Br& moj = br[omp_get_thread_num()];
        LanacTabela tabela;
#pragma omp for schedule(dynamic)
        for (long long p = 0; p < P; ++p) {
            tabela.napravi(Rp.redovi.data() + Rp.pocetak[p], Rp.pocetak[p + 1] - Rp.pocetak[p], B_);
            for (size_t i = Sp.pocetak[p]; i < Sp.pocetak[p + 1]; ++i) {
                const Red& s = Sp.redovi[i];
                tabela.za_svaki(s.key, [&](const Red& r) {
                    moj.broj.fetch_add(1, std::memory_order_relaxed);
                    moj.suma.fetch_add((uint64_t)r.payload + s.payload, std::memory_order_relaxed);
                });
            }
        }
    }
    Rezultat rez;
    for (int t = 0; t < MAKS_NITI; ++t) {
        rez.broj_redova += br[t].broj.load();
        rez.checksum += br[t].suma.load();
    }
    return rez;
}

// ---------------------------------------------------------------------------
// Mjerenja
// ---------------------------------------------------------------------------

static const int NITI_SKALIRANJE[] = {1, 2, 4, 6, 8, 12, 16};

static void mod_test() {
    Particije ref_R, ref_S, ref_Sk, x;
    particionisi_u(R, B, ref_R);
    particionisi_u(S, B, ref_S);
    particionisi_u(S_kos, B, ref_Sk);
    int ok = 0;
    for (int T : {1, 2, 3, 8, 16}) {
        omp_set_num_threads(T);
        particionisi_pool_omp_faze(S, B, x);
        provjeri(iste_particije(x, ref_S), "faze: particionisanje");
        ++ok;
        for (const auto& pr : PART_RASPOREDI) {
            std::vector<size_t> hb;
            pr.f(S_kos, B, x, hb);
            provjeri(iste_particije(x, ref_Sk), pr.ime);
            pr.f(R, B, x, hb);
            provjeri(iste_particije(x, ref_R), pr.ime);
            ok += 2;
        }
        for (const auto& jr : JOIN_RASPOREDI) {
            provjeri(isti(jr.f(ref_R, ref_S, B, nullptr), ocekivano), jr.ime);
            provjeri(isti(jr.f(ref_R, ref_Sk, B, nullptr), ocekivano_kos), jr.ime);
            ok += 2;
        }
        for (bool lazni : {false, true}) {
            Particije y;
            y.redovi.resize(S.size());
            v5omp_u_niz(S, B, y.redovi.data(), y.pocetak, lazni);
            provjeri(iste_particije(y, ref_S), "v5omp_u_niz");
            ++ok;
        }
        Particije a;
        part_atomic(S, B, a);
        provjeri(a.pocetak == ref_S.pocetak, "part_atomic: pocetak");
        Particije aR;
        part_atomic(R, B, aR);
        provjeri(isti(join_particija_lanac(aR, a, B), ocekivano), "part_atomic: join");
        provjeri(isti(join_atomic(ref_R, ref_S, B), ocekivano), "join_atomic");
        provjeri(isti(join_brojaci_po_niti<Brojaci>(ref_R, ref_S, B), ocekivano), "brojaci");
        provjeri(isti(join_brojaci_po_niti<BrojaciPoravnati>(ref_R, ref_S, B), ocekivano), "brojaci poravnati");
        ok += 4;
    }
    std::printf("test: %d od %d provjera OK\n", ok, ok);
}

// v5 sekvencijalno i v5-omp po fazama, za 1..16 niti.
static void mod_faze(int krugova) {
    Particije Rp, Sp;
    Rp.redovi.resize(R.size());
    Sp.redovi.resize(S.size());
    const int K = 5;
    for (int krug = 1; krug <= krugova; ++krug) {
        // v5, jedna nit, bez OpenMP-a (isto kao vtune_main VARIJANTA 5)
        ispisi("faze", krug, 0, "ravnomjerni", "v5", "part_R",
               medijana_ms([&] { particionisi_u(R, B, Rp); }, K));
        ispisi("faze", krug, 0, "ravnomjerni", "v5", "part_S",
               medijana_ms([&] { particionisi_u(S, B, Sp); }, K));
        ispisi("faze", krug, 0, "ravnomjerni", "v5", "join",
               medijana_ms([&] { provjeri(isti(join_particija_lanac(Rp, Sp, B), ocekivano), "v5"); }, K));

        for (int T : NITI_SKALIRANJE) {
            omp_set_num_threads(T);
            // cijeli v5-omp (kao vtune_main VARIJANTA 10)
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "ukupno", medijana_ms([&] {
                       particionisi_pool_omp(R, B, Rp);
                       particionisi_pool_omp(S, B, Sp);
                       provjeri(isti(join_particija_lanac_omp(Rp, Sp, B), ocekivano), "v5omp");
                   }, K));
            // faze, medijana po metrici iz K poziva
            std::vector<FazePart> fr, fs;
            std::vector<FazeJoin> fj;
            for (int k = 0; k < K; ++k) {
                fr.push_back(particionisi_pool_omp_faze(R, B, Rp));
                fs.push_back(particionisi_pool_omp_faze(S, B, Sp));
                fj.push_back(join_faze(join_dynamic_1, Rp, Sp, ocekivano));
            }
            auto med = [&](auto& v, auto polje) {
                std::vector<double> x;
                for (auto& e : v) x.push_back(e.*polje);
                std::sort(x.begin(), x.end());
                return x[x.size() / 2];
            };
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_R", med(fr, &FazePart::ukupno));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S", med(fs, &FazePart::ukupno));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_prije_regije", med(fs, &FazePart::prije_regije));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_hist_max", med(fs, &FazePart::hist_max));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_hist_avg", med(fs, &FazePart::hist_avg));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_prefiks", med(fs, &FazePart::prefiks));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_scatter_max", med(fs, &FazePart::scatter_max));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_S_scatter_avg", med(fs, &FazePart::scatter_avg));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_R_prefiks", med(fr, &FazePart::prefiks));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "part_R_prije_regije", med(fr, &FazePart::prije_regije));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "join", med(fj, &FazeJoin::ukupno));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "join_nit_max", med(fj, &FazeJoin::nit_max));
            ispisi("faze", krug, T, "ravnomjerni", "v5omp", "join_nit_avg", med(fj, &FazeJoin::nit_avg));
        }
        std::fflush(stdout);
    }
}

// Gornje granice: koliko RAM i jezgre mogu dati, bez joina.
//   citanje:   zbir kljuceva 88 MB (11 M redova, kao R + S)
//   upis:      upis 88 MB
//   kopiranje: 88 MB citanje + 88 MB upis (kao jedan prolaz raspodjele, ali uzastopno)
//   racunanje: sqrt + sin nad 1 M double (primjer 14 vjezbe), skoro bez pristupa memoriji
static void mod_propusnost(int krugova) {
    const size_t n = N_R + N_S;
    std::vector<Red> a(n), b(n);
    for (size_t i = 0; i < n; ++i) a[i] = {(uint32_t)i, (uint32_t)(i * 3)};
    const size_t m = 1'000'000;
    std::vector<double> ul(m), iz(m);
    for (size_t i = 0; i < m; ++i) ul[i] = 1.0 + (i % 1000) * 0.01;
    const long long nn = (long long)n, mm = (long long)m;
    const double MB = n * sizeof(Red) / 1e6;
    volatile uint64_t odvod = 0;

    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : NITI_SKALIRANJE) {
            omp_set_num_threads(T);
            const double t_cit = medijana_ms([&] {
                uint64_t z = 0;
#pragma omp parallel for schedule(static) reduction(+ : z)
                for (long long i = 0; i < nn; ++i) z += a[i].key;
                odvod = odvod + z;
            }, 7);
            const double t_upis = medijana_ms([&] {
#pragma omp parallel for schedule(static)
                for (long long i = 0; i < nn; ++i) b[i] = {(uint32_t)i, 1};
            }, 7);
            const double t_kop = medijana_ms([&] {
#pragma omp parallel for schedule(static)
                for (long long i = 0; i < nn; ++i) b[i] = a[i];
            }, 7);
            const double t_rac = medijana_ms([&] {
#pragma omp parallel for schedule(static)
                for (long long i = 0; i < mm; ++i) iz[i] = std::sqrt(ul[i]) + std::sin(ul[i]);
            }, 7);
            ispisi("propusnost", krug, T, "-", "citanje", "ms", t_cit);
            ispisi("propusnost", krug, T, "-", "citanje", "GBs", MB / t_cit);
            ispisi("propusnost", krug, T, "-", "upis", "ms", t_upis);
            ispisi("propusnost", krug, T, "-", "upis", "GBs", MB / t_upis);
            ispisi("propusnost", krug, T, "-", "kopiranje", "ms", t_kop);
            ispisi("propusnost", krug, T, "-", "kopiranje", "GBs", 2 * MB / t_kop);
            ispisi("propusnost", krug, T, "-", "racunanje", "ms", t_rac);
        }
        std::fflush(stdout);
    }
}

// Takt: svaka nit izvrsava lanac x = x * a + c (imul 3 ciklusa + add 1 ciklus = 4 ciklusa
// po iteraciji, jer svaka iteracija ceka prethodnu). GHz = 4 * iteracija / vrijeme.
static uint64_t lanac_mnozenja(uint64_t x, uint64_t a, uint64_t c, long long n) {
    for (long long i = 0; i < n; ++i) x = x * a + c;
    return x;
}

static void mod_takt(int krugova) {
    volatile uint64_t va = 6364136223846793005ull, vc = 1442695040888963407ull;
    const long long n = 200'000'000;
    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : NITI_SKALIRANJE) {
            omp_set_num_threads(T);
            double ghz_suma = 0, ghz_min = 1e9;
            int nt = 0;
            uint64_t odvod = 0;
#pragma omp parallel reduction(+ : ghz_suma, nt, odvod)
            {
                const uint64_t a = va, c = vc;
#pragma omp barrier
                const double t0 = sad();
                odvod += lanac_mnozenja((uint64_t)omp_get_thread_num(), a, c, n);
                const double s = sad() - t0;
                const double ghz = 4.0 * n / s / 1e9;
                ghz_suma += ghz;
                nt += 1;
#pragma omp critical
                ghz_min = std::min(ghz_min, ghz);
            }
            provjeri(odvod != 12345, "");
            ispisi("takt", krug, T, "-", "lanac_mnozenja", "GHz_prosjek", ghz_suma / nt);
            ispisi("takt", krug, T, "-", "lanac_mnozenja", "GHz_min", ghz_min);
        }
        std::fflush(stdout);
    }
}

// Cijena konstrukcija OpenMP-a (primjeri 2, 7 i 17 vjezbe): prazna paralelna regija,
// barrier i single, u mikrosekundama po konstrukciji.
static void mod_region(int krugova) {
    const int N = 2000;
    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : {2, 4, 8, 16}) {
            omp_set_num_threads(T);
            const double t_reg = medijana_ms([&] {
                for (int i = 0; i < N; ++i) {
#pragma omp parallel
                    { (void)omp_get_thread_num(); }
                }
            }, 5) * 1e3 / N;
            const double t_bar = medijana_ms([&] {
#pragma omp parallel
                {
                    for (int i = 0; i < N; ++i) {
#pragma omp barrier
                    }
                }
            }, 5) * 1e3 / N;
            const double t_single = medijana_ms([&] {
#pragma omp parallel
                {
                    for (int i = 0; i < N; ++i) {
#pragma omp single
                        { (void)i; }
                    }
                }
            }, 5) * 1e3 / N;
            ispisi("region", krug, T, "-", "parallel", "us", t_reg);
            ispisi("region", krug, T, "-", "barrier", "us", t_bar);
            ispisi("region", krug, T, "-", "single", "us", t_single);
        }
        std::fflush(stdout);
    }
}

static void mod_zamke(int krugova) {
    Particije Rp, Sp;
    Rp.redovi.resize(R.size());
    Sp.redovi.resize(S.size());
    std::vector<size_t> poc;
    const int K = 5;
    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : {8, 16}) {
            omp_set_num_threads(T);
            // particionisanje S (10 M redova)
            ispisi("zamke", krug, T, "ravnomjerni", "part_osnovna_pool", "ms",
                   medijana_ms([&] { v5omp_u_niz(S, B, Sp.redovi.data(), poc, false); }, K));
            ispisi("zamke", krug, T, "ravnomjerni", "part_lazni_hist", "ms",
                   medijana_ms([&] { v5omp_u_niz(S, B, Sp.redovi.data(), poc, true); }, K));
            ispisi("zamke", krug, T, "ravnomjerni", "part_atomic_hist", "ms",
                   medijana_ms([&] { part_atomic(S, B, Sp); }, K));
            ispisi("zamke", krug, T, "ravnomjerni", "part_nova_memorija_nule", "ms", medijana_ms([&] {
                       Particije nova;  // resize u funkciji upise nule (serijski) i mapira stranice
                       particionisi_pool_omp(S, B, nova);
                   }, K));
            ispisi("zamke", krug, T, "ravnomjerni", "part_nova_memorija_bez_nula", "ms", medijana_ms([&] {
                       std::unique_ptr<Red[]> nova(new Red[S.size()]);  // bez nula: stranice se mapiraju pri upisu
                       v5omp_u_niz(S, B, nova.get(), poc, false);
                   }, K));
            // join (particije iz pool varijante)
            particionisi_pool_omp(R, B, Rp);
            particionisi_pool_omp(S, B, Sp);
            ispisi("zamke", krug, T, "ravnomjerni", "join_osnovna_reduction", "ms",
                   medijana_ms([&] { provjeri(isti(join_particija_lanac_omp(Rp, Sp, B), ocekivano), "j"); }, K));
            ispisi("zamke", krug, T, "ravnomjerni", "join_atomic", "ms",
                   medijana_ms([&] { provjeri(isti(join_atomic(Rp, Sp, B), ocekivano), "ja"); }, 3));
            ispisi("zamke", krug, T, "ravnomjerni", "join_brojaci_susjedni", "ms", medijana_ms([&] {
                       provjeri(isti(join_brojaci_po_niti<Brojaci>(Rp, Sp, B), ocekivano), "jb");
                   }, 3));
            ispisi("zamke", krug, T, "ravnomjerni", "join_brojaci_poravnati", "ms", medijana_ms([&] {
                       provjeri(isti(join_brojaci_po_niti<BrojaciPoravnati>(Rp, Sp, B), ocekivano), "jp");
                   }, K));
        }
        std::fflush(stdout);
    }
}

static void mod_raspored(int krugova) {
    Particije Rp, Sp, Skp, x;
    particionisi_u(R, B, Rp);
    particionisi_u(S, B, Sp);
    particionisi_u(S_kos, B, Skp);
    x.redovi.resize(S.size());
    std::vector<size_t> hb;
    const int K = 7;
    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : {8, 16}) {
            omp_set_num_threads(T);
            for (int kos = 0; kos < 2; ++kos) {
                const Particije& Spp = kos ? Skp : Sp;
                const Rezultat& ok = kos ? ocekivano_kos : ocekivano;
                const char* pod = kos ? "neravnomjerni" : "ravnomjerni";
                for (const auto& jr : JOIN_RASPOREDI) {
                    std::vector<FazeJoin> v;
                    for (int k = 0; k < K; ++k) v.push_back(join_faze(jr.f, Rp, Spp, ok));
                    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.ukupno < b.ukupno; });
                    const FazeJoin& m = v[v.size() / 2];
                    ispisi("raspored", krug, T, pod, std::string("join_") + jr.ime, "ms", m.ukupno);
                    ispisi("raspored", krug, T, pod, std::string("join_") + jr.ime, "nit_max_ms", m.nit_max);
                    ispisi("raspored", krug, T, pod, std::string("join_") + jr.ime, "nit_avg_ms", m.nit_avg);
                }
                const std::vector<Red>& ul = kos ? S_kos : S;
                for (const auto& pr : PART_RASPOREDI)
                    ispisi("raspored", krug, T, pod, std::string("part_") + pr.ime, "ms",
                           medijana_ms([&] { pr.f(ul, B, x, hb); }, K));
            }
        }
        std::fflush(stdout);
    }
}

// Samo particionisanje, bez joina izmedju, a redoslijed varijanti se svaki krug pomjera
// za jedno mjesto, pa je svaka varijanta podjednako cesto prva i zadnja. Provjera da
// razlike izmedju rasporeda nisu posljedica redoslijeda mjerenja.
static void mod_raspored_part(int krugova) {
    Particije x;
    x.redovi.resize(S.size());
    std::vector<size_t> hb;
    const int V = (int)(sizeof(PART_RASPOREDI) / sizeof(PART_RASPOREDI[0]));
    for (int krug = 1; krug <= krugova; ++krug) {
        for (int T : {8, 16}) {
            omp_set_num_threads(T);
            for (int kos = 0; kos < 2; ++kos) {
                const std::vector<Red>& ul = kos ? S_kos : S;
                const char* pod = kos ? "neravnomjerni" : "ravnomjerni";
                for (int j = 0; j < V; ++j) {
                    const auto& pr = PART_RASPOREDI[(j + krug) % V];
                    ispisi("raspored_part", krug, T, pod, std::string("part_") + pr.ime, "ms",
                           medijana_ms([&] { pr.f(ul, B, x, hb); }, 7));
                }
            }
        }
        std::fflush(stdout);
    }
}

int main(int argc, char** argv) {
    const std::string mod = argc > 1 ? argv[1] : "test";
    const int krugova = argc > 2 ? std::atoi(argv[2]) : 5;
    pripremi_podatke();
    // Zagrijavanje: niti se prave pri prvoj paralelnoj regiji.
#pragma omp parallel
    { (void)omp_get_thread_num(); }

    if (mod == "test") { mod_test(); return 0; }
    std::printf("mod,krug,niti,podaci,varijanta,metrika,vrijednost\n");
    if (mod == "faze") mod_faze(krugova);
    else if (mod == "propusnost") mod_propusnost(krugova);
    else if (mod == "takt") mod_takt(krugova);
    else if (mod == "region") mod_region(krugova);
    else if (mod == "zamke") mod_zamke(krugova);
    else if (mod == "raspored") mod_raspored(krugova);
    else if (mod == "raspored_part") mod_raspored_part(krugova);
    else { std::fprintf(stderr, "nepoznat mod: %s\n", mod.c_str()); return 1; }
    return 0;
}
