// Test: particionisi_u4 (v7, unrolling po 4 reda) mora dati bajt-po-bajt isti
// izlaz kao particionisi_u (v5): iste redove istim redoslijedom i iste pocetke
// particija. Provjera memcmp-om za vise velicina (i onih koje nisu djeljive sa 4,
// da se pokrije ostatak petlje) i za B = 0..14.
//
// Prevodjenje i pokretanje (MSYS2 UCRT64):
//   g++ -O2 -std=c++17 test_unroll.cpp -o bin/gcc/test_unroll.exe && bin/gcc/test_unroll.exe

#include "radix_join.hpp"

#include <cstring>

int main() {
    const size_t velicine[] = {0, 1, 3, 4, 5, 7, 1000, 1003, 65537, 1'000'000, 10'000'001};
    int greske = 0, testova = 0;

    for (size_t n : velicine) {
        std::vector<Red> R, S;
        generisi(n > 0 ? n : 1, n, R, S);  // S: n redova sa slucajnim kljucevima

        for (int B = 0; B <= 14; ++B) {
            Particije a, b;
            particionisi_u(S, B, a);
            particionisi_u4(S, B, b);
            ++testova;

            const bool isti_pocetak = a.pocetak.size() == b.pocetak.size() &&
                std::memcmp(a.pocetak.data(), b.pocetak.data(),
                            a.pocetak.size() * sizeof(size_t)) == 0;
            const bool isti_redovi = a.redovi.size() == b.redovi.size() &&
                (a.redovi.empty() || std::memcmp(a.redovi.data(), b.redovi.data(),
                                                 a.redovi.size() * sizeof(Red)) == 0);
            if (!isti_pocetak || !isti_redovi) {
                std::printf("RAZLIKA: n = %zu, B = %d (pocetak %s, redovi %s)\n", n, B,
                            isti_pocetak ? "isti" : "RAZLICIT", isti_redovi ? "isti" : "RAZLICITI");
                ++greske;
            }
        }
    }
    std::printf("%s: %d od %d testova isto\n", greske ? "GRESKA" : "OK", testova - greske, testova);
    return greske ? 1 : 0;
}
