// Test za verzije 8 (OpenMP), 9 (OpenMP + SIMD), 10 i 11 (kao 8 i 9, bez unrollinga):
//   1) particionisi_omp, particionisi_omp_simd, particionisi_pool_omp i
//      particionisi_pool_omp_simd moraju dati bajt po bajt isti izlaz
//      kao particionisi_u (memcmp na redovi i pocetak), za iste velicine kao
//      test_unroll.cpp, B = 0..14 i 1, 2, 3, 4, 8 i 16 niti. Velicine manje od
//      broja niti znace prazne komade, i to mora raditi.
//   2) join_particija_lanac_omp i join_particija_lanac_omp_simd moraju dati isti
//      Rezultat kao join_particija_lanac.
//
// Sa argumentom "faze" umjesto testa mjeri posebno particionisanje (R + S) i
// join po particijama, za v5 i v7 (sekvencijalno), v8, v9, v10 i v11, R = 1 M, S = 10 M.
//
// Prevodjenje i pokretanje:
//   GCC (MSYS2 UCRT64):
//     g++ -O2 -std=c++17 -fopenmp -static test_omp.cpp -o bin/gcc/test_omp.exe && bin/gcc/test_omp.exe
//   MSVC (x64 Native Tools Command Prompt; /openmp:experimental zbog omp simd):
//     cl /nologo /O2 /EHsc /std:c++17 /openmp:experimental /DRJ_OMP_SIMD test_omp.cpp /Fo:bin\obj\ /Fe:bin\test_omp.exe && bin\test_omp.exe

#include "radix_omp.hpp"

#include <chrono>
#include <cstring>

static bool iste_particije(const Particije& a, const Particije& b) {
    const bool isti_pocetak = a.pocetak.size() == b.pocetak.size() &&
        std::memcmp(a.pocetak.data(), b.pocetak.data(), a.pocetak.size() * sizeof(size_t)) == 0;
    const bool isti_redovi = a.redovi.size() == b.redovi.size() &&
        (a.redovi.empty() || std::memcmp(a.redovi.data(), b.redovi.data(),
                                         a.redovi.size() * sizeof(Red)) == 0);
    return isti_pocetak && isti_redovi;
}

static int test() {
    const size_t velicine[] = {0, 1, 3, 4, 5, 7, 1000, 1003, 65537, 1'000'000, 10'000'001};
    const int niti[] = {1, 2, 3, 4, 8, 16};
    int greske = 0, testova = 0;

    // 1) particionisanje
    for (size_t n : velicine) {
        std::vector<Red> R, S;
        generisi(n > 0 ? n : 1, n, R, S);  // S: n redova sa slucajnim kljucevima
        for (int B = 0; B <= 14; ++B) {
            Particije ocek;
            particionisi_u(S, B, ocek);
            for (int t : niti) {
                omp_set_num_threads(t);
                // v8, v9, v10, v11: sve moraju dati isti izlaz kao particionisi_u
                const struct { int verzija; void (*f)(const std::vector<Red>&, int, Particije&); } fje[] = {
                    {8, particionisi_omp}, {9, particionisi_omp_simd},
                    {10, particionisi_pool_omp}, {11, particionisi_pool_omp_simd}};
                for (const auto& v : fje) {
                    Particije p;
                    v.f(S, B, p);
                    ++testova;
                    if (!iste_particije(ocek, p)) {
                        std::printf("RAZLIKA u particijama v%d: n = %zu, B = %d, niti = %d\n", v.verzija, n, B, t);
                        ++greske;
                    }
                }
            }
        }
    }
    const int testova_part = testova;

    // 2) join po particijama
    const size_t velicine_join[][2] = {{1, 0}, {1, 1}, {3, 7}, {1000, 1003}, {65537, 100000}, {1'000'000, 10'000'000}};
    for (const auto& v : velicine_join) {
        std::vector<Red> R, S;
        generisi(v[0], v[1], R, S);
        const Rezultat ocekivano = ocekivani_rezultat(S);
        for (int B : {0, 4, 8, 10, 14}) {
            Particije Rp, Sp;
            particionisi_u(R, B, Rp);
            particionisi_u(S, B, Sp);
            const Rezultat sekv = join_particija_lanac(Rp, Sp, B);
            for (int t : niti) {
                omp_set_num_threads(t);
                const Rezultat r8 = join_particija_lanac_omp(Rp, Sp, B);
                const Rezultat r9 = join_particija_lanac_omp_simd(Rp, Sp, B);
                testova += 2;
                if (!isti(r8, sekv) || !isti(r8, ocekivano)) {
                    std::printf("RAZLIKA u joinu v8: R = %zu, S = %zu, B = %d, niti = %d\n", v[0], v[1], B, t);
                    ++greske;
                }
                if (!isti(r9, sekv) || !isti(r9, ocekivano)) {
                    std::printf("RAZLIKA u joinu v9: R = %zu, S = %zu, B = %d, niti = %d\n", v[0], v[1], B, t);
                    ++greske;
                }
            }
        }
    }

    std::printf("particionisanje: %d testova, join: %d testova\n", testova_part, testova - testova_part);
    std::printf("%s: %d od %d testova isto\n", greske ? "GRESKA" : "OK", testova - greske, testova);
    return greske ? 1 : 0;
}

// Minimum od `ponavljanja` mjerenja, u ms.
template <class F>
static double min_ms(int ponavljanja, F f) {
    using sat = std::chrono::steady_clock;
    double m = 1e30;
    for (int k = 0; k < ponavljanja; ++k) {
        const auto t0 = sat::now();
        f();
        m = std::min(m, std::chrono::duration<double, std::milli>(sat::now() - t0).count());
    }
    return m;
}

static int faze() {
    std::vector<Red> R, S;
    generisi(1'000'000, 10'000'000, R, S);
    Particije Rp, Sp;
    Rp.redovi.resize(R.size());
    Sp.redovi.resize(S.size());
    Rezultat rez;
    const int K = 20;

    std::printf("verzija,niti,B,particionisanje_ms,join_ms\n");
    for (int B : {8, 10}) {
        // v5 i v7: sekvencijalno, bez OpenMP-a
        const double p5 = min_ms(K, [&] { particionisi_u(R, B, Rp); particionisi_u(S, B, Sp); });
        const double j5 = min_ms(K, [&] { rez = join_particija_lanac(Rp, Sp, B); });
        std::printf("v5,1,%d,%.1f,%.1f\n", B, p5, j5);
        const double p7 = min_ms(K, [&] { particionisi_u4(R, B, Rp); particionisi_u4(S, B, Sp); });
        const double j7 = min_ms(K, [&] { rez = join_particija_lanac(Rp, Sp, B); });
        std::printf("v7,1,%d,%.1f,%.1f\n", B, p7, j7);
        for (int t : {1, 2, 4, 8, 16}) {
            omp_set_num_threads(t);
#pragma omp parallel
            { (void)omp_get_thread_num(); }  // zagrijavanje niti
            const double p8 = min_ms(K, [&] { particionisi_omp(R, B, Rp); particionisi_omp(S, B, Sp); });
            const double j8 = min_ms(K, [&] { rez = join_particija_lanac_omp(Rp, Sp, B); });
            std::printf("v8,%d,%d,%.1f,%.1f\n", t, B, p8, j8);
            const double p9 = min_ms(K, [&] { particionisi_omp_simd(R, B, Rp); particionisi_omp_simd(S, B, Sp); });
            const double j9 = min_ms(K, [&] { rez = join_particija_lanac_omp_simd(Rp, Sp, B); });
            std::printf("v9,%d,%d,%.1f,%.1f\n", t, B, p9, j9);
            // v10 i v11: particionisanje bez unrollinga, join isti kao v8 i v9
            const double p10 = min_ms(K, [&] { particionisi_pool_omp(R, B, Rp); particionisi_pool_omp(S, B, Sp); });
            const double j10 = min_ms(K, [&] { rez = join_particija_lanac_omp(Rp, Sp, B); });
            std::printf("v10,%d,%d,%.1f,%.1f\n", t, B, p10, j10);
            const double p11 = min_ms(K, [&] { particionisi_pool_omp_simd(R, B, Rp); particionisi_pool_omp_simd(S, B, Sp); });
            const double j11 = min_ms(K, [&] { rez = join_particija_lanac_omp_simd(Rp, Sp, B); });
            std::printf("v11,%d,%d,%.1f,%.1f\n", t, B, p11, j11);
        }
    }
    return isti(rez, ocekivani_rezultat(S)) ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "faze") == 0) return faze();
    return test();
}
