# Hash join: jedanaest verzija

Kratak pregled jedanaest implementacija (sedam jednonitnih i četiri višenitne) hash joina `R ⋈ S` po ključu (`R.key = S.key`), sa ključnim razlikama, rezultatima mjerenja, [profiliranjem u VTune-u](#profiliranje-u-vtune-u), [poređenjem sa DuckDB-om](#poređenje-sa-duckdb-om) i [poređenjem sa Balkesenovim radix joinom](#poređenje-sa-balkesenovim-radix-joinom-eth-zürich). Uputstvo za pokretanje je u [README.md](README.md).

## Zadatak

- **R** (build strana, manja): ključevi `0..N_R−1`, svaki tačno jednom, izmiješani.
- **S** (probe strana, veća): slučajni ključevi iz `0..N_R−1`.
- Red je par `(key, payload)` od 4 + 4 bajta.
- Svaki red iz S ima tačno jedan par u R, pa join vraća `N_S` redova. Ispravnost se provjerava brojem redova i checksum-om (zbir `R.payload + S.payload`), izračunatim bez joina.

Hash join ima dvije faze:
- **build:** od R napravi hash tabelu;
- **probe:** za svaki red iz S potraži ključ u tabeli.

## Jedanaest verzija ukratko

**Sekvencijalne verzije (jedna nit)**

| | Particionisanje | Raspored bucketa | Broj tabela |
|---|---|---|---|
| **1. naivni** | ne | lista čvorova (`CvorTabela`) | jedna, za cijelu R |
| **2. radix čvorovi** | da, 2^B particija | lista čvorova (`CvorTabela`) | nova za svaku particiju |
| **3. radix lanac** | da, 2^B particija | lanac kroz nizove indeksa (`LanacTabela`) | jedna, ponovo korištena |
| **4. radix CSR** | da, 2^B particija | uzastopan komad jednog niza (`CsrTabela`) | jedna, ponovo korištena |
| **5. radix lanac pool** | da, u bafere zauzete unaprijed | lanac kroz nizove indeksa (`LanacTabela`) | jedna, ponovo korištena |
| **6. radix lanac opt** | da, u bafere zauzete unaprijed, preko write-combining bafera | lanac kroz nizove indeksa | jedna, zauzeta za najveću particiju |
| **7. radix lanac unroll** | da, u bafere zauzete unaprijed, sa unrollingom po 4 reda | lanac kroz nizove indeksa (`LanacTabela`) | jedna, ponovo korištena |

**Paralelne verzije (OpenMP)**, paralelizacije verzija 7 i 5:

| | naziv u prikazu | Particionisanje | Raspored bucketa | Broj tabela |
|---|---|---|---|---|
| **8. radix lanac omp** | **v7-omp** | kao 7 (unrolling po 4), u više niti: svaka nit svoj komad i svoj histogram | lanac kroz nizove indeksa (`LanacTabela`) | jedna po niti |
| **9. radix lanac omp simd** | **v7-omp-simd** | kao 8, particije bloka od 256 redova računa SIMD petlja | lanac kroz nizove indeksa, hash bloka SIMD-om (`LanacTabelaSimd`) | jedna po niti |
| **10. radix lanac pool omp** | **v5-omp** | kao 5 (bez unrollinga), u više niti, inače isto kao 8 | lanac kroz nizove indeksa (`LanacTabela`) | jedna po niti |
| **11. radix lanac pool omp simd** | **v5-omp-simd** | kao 10, particije bloka od 256 redova računa SIMD petlja | lanac kroz nizove indeksa, hash bloka SIMD-om (`LanacTabelaSimd`) | jedna po niti |

Naziv svake verzije je način joina + raspored hash tabele. Verzije 2–4 imaju isto particionisanje i razlikuju se samo po tome kako su redovi jednog bucketa smješteni u memoriji. Verzija 5 je verzija 3 kojoj se mijenja samo memorija za particije. Verzije 6 i 7 su verzija 5 sa dvije različite optimizacije particionisanja, nastale na osnovu VTune analize. Verzija 8 je verzija 7 u više niti, a verzija 9 je verzija 8 sa SIMD računanjem particija i hasha. Verzije 10 i 11 su isto to, ali polaze od verzije 5: jedina razlika prema 8 i 9 je particionisanje bez unrollinga. Svaka sljedeća verzija mijenja jednu stvar, pa se u mjerenju vidi efekat svake promjene posebno.

**Nazivi paralelnih verzija.** Paralelne verzije se u tekstu, tabelama i u [`docs/vtune_poredjenje.html`](docs/vtune_poredjenje.html) zovu po verziji od koje polaze: **v7-omp** (v8), **v7-omp-simd** (v9), **v5-omp** (v10) i **v5-omp-simd** (v11). Programi, `VARIJANTA` u `vtune_main.cpp`, CSV-ovi i VTune sažeci zadržavaju brojeve 8–11 (npr. `v10_radix_lanac_pool_omp.exe` je v5-omp).

Verzije 1–5 mjeri [`main.cpp`](main.cpp) (tabele u [Rezultatima](#rezultati)). Verzije 6–11 postoje samo u programima za VTune ([`vtune_main.cpp`](vtune_main.cpp)), pa su njihovi rezultati u sekcijama [6. Radix lanac opt](#6-radix-lanac-opt-write-combining-baferi), [7. Radix lanac unroll](#7-radix-lanac-unroll-particionisanje-sa-unrollingom-po-4-reda), [8. v7-omp](#8-radix-lanac-openmp-verzija-7-u-više-niti), [9. v7-omp-simd](#9-radix-lanac-openmp--simd-verzija-8-sa-vektorizovanim-hashom), [10. i 11. v5-omp i v5-omp-simd](#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd) i [Profiliranje u VTune-u](#profiliranje-u-vtune-u).

## 1. Naivni hash join

Fajlovi: [`hash_join.hpp`](hash_join.hpp), [`cvor_tabela.hpp`](cvor_tabela.hpp)

Jedna hash tabela za cijelu R, pa probe svakim redom S.

**Problem:** kad tabela ne stane u keš, skoro svaki probe skače na nasumično mjesto u RAM-u (~1,2–2,2 LLC promašaja po redu). Probe tako troši skoro svo vrijeme.

Hash tabela je **namjerno spora referentna verzija**, sa numerisanim slabostima:

| | Slabost |
|---|---|
| [1] | svaki red u posebnom čvoru alociranom sa `new`, pa je obilazak lanca pointer chasing |
| [2] | red se kopira u čvor, plus 8 B pokazivača po redu |
| [3] | `%` (dijeljenje) u hash funkciji umjesto `&` maske |
| [4] | broj bucketa = n, pa su lanci duži nego sa 2n |
| [5] | probe obilazi cijeli lanac s grananjem |
| [6] | u radix joinu se za svaku particiju alocira nova tabela |

## 2. Radix čvorovi

Fajlovi: [`radix_join.hpp`](radix_join.hpp) (`particionisi`, `join_particija_cvorovi`)

**Ideja:** obje tabele se prvo podijele na 2^B particija po donjih B bitova ključa. Redovi sa istim ključem uvijek završe u particiji istog broja, pa je dovoljno spojiti `R_p` sa `S_p`. Tabela jedne particije je mala i stane u keš.

```
1) PARTICIONISANJE (histogram -> prefiksni zbir -> raspodjela)
   R -> R_0 | R_1 | ... | R_{P-1}        S -> S_0 | S_1 | ... | S_{P-1}

2) JOIN PO PARTICIJAMA
   za svaki p:  build(R_p)  ->  probe(S_p)
```

**Pomak u hashu:** svi ključevi jedne particije imaju istih donjih B bitova. Hash ih zato preskače (`key >> B`). Inače bi svi ključevi particije pali u mali broj bucketa i lanci bi postali ogromni.

**Razlika prema naivnom:** isti hash join, ali po malim particijama. Plaća se dodatna faza particionisanja.

## 3. Radix lanac (lanac kroz nizove indeksa)

Fajl: [`lanac_tabela.hpp`](lanac_tabela.hpp) (`join_particija_lanac`)

Isto particionisanje, ali tabela bez čvorova:

```
_prvi[b]     = indeks prvog reda u bucketu b
_sljedeci[i] = indeks sljedećeg reda u istom bucketu
redovi       = ostaju u particiji, ne kopiraju se
```

**Razlika prema verziji 2:** uklanja slabosti [1], [2], [3] i [6]:
- nema `new`/`delete` po redu ni po particiji;
- cijela tabela su dva uzastopna niza `uint32_t`;
- broj bucketa je stepen dvojke, pa se računa `&` umjesto `%`;
- jedna tabela se ponovo koristi za sve particije.

Bucket je i dalje **lanac** kroz niz, pa [4] i [5] ostaju.

## 4. Radix CSR (bucket kao uzastopan komad niza)

Fajl: [`csr_tabela.hpp`](csr_tabela.hpp) (`join_particija_csr`)

Build preuredi redove particije **po bucketima**, istim postupkom kao particionisanje, pa redovi istog bucketa stoje jedan do drugog:

```
histogram (redova po bucketu):   2    3    0    1
_pocetak (prefiksni zbir):     0    2    5    5    6
_redovi:                       [ 12 20 | 7 3 9 | 15 ]
                                 b0      b1      b3
```

Bucket `b` je `_redovi[_pocetak[b]] .. _redovi[_pocetak[b+1] − 1]`.

Naziv CSR (*compressed sparse row*) dolazi od istog rasporeda kod rijetkih matrica: jedan niz vrijednosti i niz početaka redova.

**Razlika prema verziji 3:** uklanja slabost [5]. Nema lanca, probe unaprijed zna gdje bucket počinje i završava, a redovi bucketa su jedan do drugog. Sve ostalo je isto kao u verziji 3.

**Cijena:** build mora premjestiti svaki red na njegovo mjesto u bucketu, umjesto da upiše samo indeks.

## 5. Radix lanac pool (memorija za particije zauzeta unaprijed)

Fajlovi: [`radix_join.hpp`](radix_join.hpp) (`particionisi_u`), [`main.cpp`](main.cpp) (`mjeri_radix_pool`)

Nakon verzije 3 join po particijama traje ~30% vremena, a **particionisanje ~70%**. Polovina particionisanja pri tome nije sam posao, nego traženje memorije. Svako pokretanje traži ~8 B po redu nove memorije za particionisane R i S (~88 MB za 1 M / 10 M). Kernel pri prvom upisu mapira i nulira svaku stranicu od 4 KB (page fault).

Verzija 5 zato zauzme bafere za particije **jednom, prije mjerenja**, a svako pokretanje samo prepiše već mapiranu memoriju. Tako rade i baze: imaju memorijski pool i ne traže memoriju od operativnog sistema za svaki upit.

```
verzije 2–4:  svako pokretanje   particionisi(R, B)        -> nova memorija, page faultovi
verzija 5:    jednom, unaprijed  Rp.redovi.resize(N_R) ...
              svako pokretanje   particionisi_u(R, B, Rp)  -> prepisuje postojeću memoriju
```

**Razlika prema verziji 3:** hash tabela i join po particijama su isti; mijenja se samo gdje particionisanje piše. `particionisi()` je postala omotač oko `particionisi_u()`, pa je logika particionisanja zajednička za sve radix verzije.

**Šta ova verzija mjeri, a šta ne.** Verzija 5 mjeri isti algoritam kao verzija 3, ali bez cijene dobijanja nove memorije od operativnog sistema. Program pokreće join 11 puta (1 zagrijavanje + 10 mjerenja): verzije 2–4 plaćaju page faultove u svakom pokretanju, a verzija 5 jednom, izvan mjerenja.

- **Kad je to stvarno ubrzanje:** kad isti proces izvršava mnogo joinova, kao server baze podataka koji radi satima. Baza ne vraća memoriju sistemu nakon upita, nego je čuva u memorijskom poolu, pa sljedeći upit dobija već mapiranu memoriju. Nije potrebno unaprijed znati koliko će biti joinova; dovoljno je da se memorija ne vraća.
- **Kad nije:** za jedan, izolovan join. Memoriju za particije program mora jednom dobiti od sistema, pa tada verzija 5 traje isto kao verzija 3.
- **Šta pokazuje razlika 3 → 5:** koliko košta traženje nove memorije, ~polovinu particionisanja. Za jedan join bi tu pomogle druge tehnike, npr. velike stranice (2 MB umjesto 4 KB, pa ~500× manje page faultova) ili particionisanje bez pune kopije S.

Verzije 2–4 plaćaju page faultove u svakom pokretanju i zbog jednog detalja glibc-a: blok od desetina MB `malloc` dobija posebnim mapiranjem i vraća ga sistemu odmah nakon `free`, pa ga sljedeće pokretanje traži ispočetka.

## 6. Radix lanac opt (write-combining baferi)

Fajl: [`radix_opt.hpp`](radix_opt.hpp) (`particionisi_opt`, `join_particija_opt`). Postoji samo kao VTune program `v6_radix_lanac_opt.exe`.

VTune je za verziju 5 pokazao da je ~20% ciklusa Store Bound, skoro sve zbog DTLB-a (DTLB Store Overhead ~31%, Store STLB Hit ~29%). Uzrok je particionisanje: sa B = 8 svaki red se upisuje u jednu od 256 particija, pa upisi stalno skaču po 256 različitih stranica od 4 KB, a L1 DTLB ima ~64 ulaza.

Verzija 6 mijenja tri stvari u odnosu na verziju 5:

1. **Software write-combining baferi** (tehnika iz Balkesen et al., ICDE 2013). Svaka particija ima bafer od jedne keš linije (64 B = 8 redova), poravnat na 64 B. Svi baferi (16 KB za B = 8) stanu u L1 i u 4 stranice. Kad se bafer napuni, cijela linija ide u particiju non-temporal upisom (`_mm_stream_si128`), koji zaobilazi keš. Upisa na udaljene stranice je 8× manje.
2. **`__restrict` i lokalni pokazivači** u petljama (tehnika iz Lab1), da kompajler ne mora ponovo čitati pokazivače vektora u svakoj iteraciji.
3. **Particionisanje i join su `noinline`**, pa ih VTune prikazuje kao posebne funkcije. Nizovi hash tabele se zauzimaju jednom, na veličinu najveće particije.

**Rezultat: ciljani problem je riješen, ali verzija nije brža.** Mjereno GCC-om (-O2) na i7-11800H, Windows, prosjek 20 zagrijanih pokretanja, R = 1 M, S = 10 M:

| B | particionisanje v5 | particionisanje v6 | join v5 | join v6 |
|---|---|---|---|---|
| 6 | 21,5 ms | 35,2 ms | 16,5 ms | 16,0 ms |
| 8 | 31,3 ms | 34,4 ms | 13,7 ms | 13,0 ms |
| 10 | 38,5 ms | 43,7 ms | 13,1 ms | 12,9 ms |
| 12 | 62,6 ms | 50,8 ms | 12,7 ms | 12,7 ms |
| 14 | 92,4 ms | 66,6 ms | 12,9 ms | 12,8 ms |

- Join po particijama je 3–5% brži za B = 6–10.
- Particionisanje sa write-combining baferima je brže tek od B ≈ 11. Tada ima 2048 ili više particija, više nego što STLB ima ulaza, pa v5 promašuje i drugi nivo TLB-a. Na B = 8 su promašaji samo L1 DTLB-a, koje procesor dobrim dijelom preklopi s drugim radom.
- Verzija 5 je i dalje brža od verzije 6 sa B = 8 (45,4 prema 48,1 ms po joinu). Kasnije je [verzija 7](#7-radix-lanac-unroll-particionisanje-sa-unrollingom-po-4-reda) postala najbrža jednonitna verzija.

VTune pokazuje i zašto (v5 → v6): Store Bound pada sa 19,6% na 6,4%, ali Bad Speculation raste sa 0% na 18% (provjera „je li bafer pun” je nepredvidiv skok za svaki red), L1 Bound sa 6,8% na 17,4% (bafer se čita odmah nakon upisa, pa store forwarding ne uspijeva), a broj instrukcija po redu sa 37,6 na 44,7. CPI je bolji (0,478 → 0,425), ali program je sporiji, jer radi više posla. Manji broj zastoja nije isto što i brži program.

## 7. Radix lanac unroll (particionisanje sa unrollingom po 4 reda)

Fajl: [`radix_join.hpp`](radix_join.hpp) (`particionisi_u4`). Postoji samo kao VTune program `v7_radix_lanac_unroll.exe`. Verzija 5 ostaje nepromijenjena, pa se mogu porediti.

VTune (Microarchitecture Exploration, verzija 5, posebno pokretanje) pokazuje da `particionisi_u` uzima ~70% vremena, uz CPI 0,85, Back-End Bound 66%, Memory Bound 44% i L1 Bound 17%. Procesor uglavnom čeka. Petlja particionisanja ima dug lanac zavisnosti: učitaj red → izračunaj particiju → učitaj brojač → povećaj ga → upiši. Kad dva uzastopna reda idu u istu particiju, drugi mora čekati da se prvi brojač upiše i ponovo pročita.

**Ideja: dati procesoru više nezavisnog posla po iteraciji.** Verzija 7 je verzija 5 sa *loop unrollingom* (petlja obrađuje 4 reda po iteraciji umjesto jednog) u obje petlje particionisanja:

1. **Histogram u 4 odvojena niza brojača** (`h0..h3`). Red `i` broji u `h0`, red `i+1` u `h1` itd., pa uzastopni redovi nikad ne čekaju jedan drugog na istom brojaču. Na kraju se 4 niza saberu u prefiksnom zbiru.
2. **Raspodjela u dva koraka po iteraciji:** prvo se učitaju 4 reda i izračunaju 4 particije (nezavisan posao, koji procesor može raditi istovremeno), pa tek onda idu 4 upisa.

Izlaz je bajt po bajt isti kao kod `particionisi_u`. To provjerava [`test_unroll.cpp`](test_unroll.cpp) (`memcmp` na `redovi` i `pocetak`, 11 veličina ulaza, uključujući one koje nisu djeljive sa 4, i B = 0–14: 165 od 165 testova isto). Obje funkcije su `noinline` (makro `RJ_NOINLINE`), pa ih VTune prikazuje kao posebne funkcije. Za verziju 5 se time vrijeme nije promijenilo (prije 83–87 ms, poslije 80–85 ms po joinu, B = 8, oba mjerenja na bateriji).

**Rezultat na ovom računaru: v7 je 2–4% brža, sa oba kompajlera.** i7-11800H, Windows, R = 1 M, S = 10 M. Vremena su iz programa `vtune_main` (3 s po pokretanju, ms po joinu).

Na struji, režim Best performance, medijana 5 naizmjeničnih pokretanja, B = 8 (svih 7 verzija su u [Profiliranju u VTune-u](#profiliranje-u-vtune-u)):

| kompajler | v5 radix lanac pool | v7 radix lanac unroll | v7 / v5 |
|---|---|---|---|
| GCC 16.2 -O2 | 47,3 ms (46,7–48,8) | 46,4 ms (46,0–47,9) | 0,98 |
| MSVC 19.44 /O2 | 48,9 ms (47,8–50,2) | 47,4 ms (47,1–49,3) | 0,97 |

Razlika od 1–2 ms je reda veličine šuma jednog pokretanja (2–3 ms), pa je potvrđena sa 30 naizmjeničnih krugova. Oni su mjereni na bateriji, pa su sva vremena ~1,7× veća, ali omjer v7 / v5 važi:

| | v5, medijana | v7, medijana | v7 / v5 | v7 brža u |
|---|---|---|---|---|
| GCC, B = 8 | 77,4 ms | 75,5 ms | 0,976 | 24 od 30 krugova |
| GCC, B = 6 | 63,4 ms | 60,7 ms | 0,957 | 26 od 30 |
| MSVC, B = 8 | 81,2 ms | 79,2 ms | 0,975 | 25 od 30 |
| MSVC, B = 6 | 65,8 ms | 63,0 ms | 0,957 | 26 od 30 |

Da je razlika slučajna, v7 ne bi bila brža u 24–26 od 30 krugova (vjerovatnoća za to je ispod 0,1%). Prva 3 pokretanja, bez ponavljanja, nisu pokazala razliku: šum je bio veći od nje.

Samo particionisanje S (10 M redova), GCC, minimum od 30 ponavljanja, dva pokretanja (na bateriji, pa vrijede omjeri):

| B | `particionisi_u` (v5) | `particionisi_u4` (v7) | v7 / v5 |
|---|---|---|---|
| 4 | 25,2–25,5 ms | 29,0–29,7 ms | 1,14–1,18 (sporije) |
| 6 | 25,7–26,7 ms | 24,5–25,0 ms | 0,94–0,95 |
| 8 | 42,1–42,2 ms | 40,7–40,8 ms | 0,97 |
| 10 | 49,4–49,7 ms | 48,4–49,2 ms | 0,97–1,00 |
| 12 | 81,3–82,5 ms | 81,9–85,2 ms | 0,99–1,05 |

- Pri B = 6–8 je particionisanje 3–6% brže. Particionisanje je ~60–70% joina, pa je ukupno ~2–4%, kao gore.
- Pri B = 4 je unrolling 14–18% sporiji. Sa 16 particija je histogram mali i ionako u L1. Četiri niza brojača ne donose ništa, a dodatno sabiranje i duža petlja koštaju.
- Pri B ≥ 10 nema efekta. Tada dominiraju promašaji DTLB-a pri upisu (vidi [verziju 6](#6-radix-lanac-opt-write-combining-baferi)), a unrolling ih ne smanjuje.
- Na Xeon serveru je unrolling ubrzao raspodjelu ~20% pri B = 8, a pri B = 4 ju je takođe usporio. Smjer je isti, ali je na ovom procesoru dobitak mnogo manji.

**Šta pokazuje VTune (v5 → v7, B = 8):**

| | GCC v5 | GCC v7 | MSVC v5 | MSVC v7 |
|---|---|---|---|---|
| instrukcije po redu | 37,6 | 36,7 | 47,8 | 41,4 |
| CPI | 0,478 | 0,548 | 0,423 | 0,489 |
| L1 Latency Dependency | 22,8% | 15,0% | 22,0% | 21,7% |
| Core Bound | 24,9% | 21,6% | 19,7% | 20,5% |
| Store Bound | 19,6% | 28,8% | 27,7% | 28,6% |
| DTLB Store Overhead | 30,8% | 35,7% | 43,6% | 40,4% |

- **Kod GCC-a unrolling pogađa ono što je trebao.** Zastoji zbog čekanja na prethodni rezultat iz L1 (L1 Latency Dependency) padaju sa 22,8 na 15,0%: to je lanac "učitaj brojač → povećaj → upiši". Usko grlo se pomjera na upise: Store Bound raste sa 19,6 na 28,8%, jer procesor brže stiže do upisa, a oni i dalje idu na 256 stranica (DTLB). To je problem koji je rješavala [verzija 6](#6-radix-lanac-opt-write-combining-baferi), a unrolling ga ne mijenja.
- **Kod MSVC-a je dobitak u broju instrukcija** (−13% po redu). Zastoji ostaju skoro isti.
- **CPI je kod v7 lošiji, a program je brži**, jer izvršava manje instrukcija. Isti zaključak kao kod v6, samo u suprotnom smjeru.
- Heavy Operations su se u pojedinačnim pokretanjima kretale od 0 do 23% (i za v5), pa ta metrika ovdje nije pouzdana i nije uzeta u obzir.

## Paralelne verzije

Sekcije 8–11 opisuju paralelizaciju OpenMP-om. Verzije 8 i 9 (v7-omp, v7-omp-simd) polaze od verzije 7, a verzije 10 i 11 (v5-omp, v5-omp-simd) od verzije 5. Join po particijama je u sve četiri isti, a razlikuju se samo po particionisanju.

Zašto paralelizacija daje samo ~3,2–3,4× sa 16 niti, opisuju dva posebna dokumenta, zasnovana na mjerenjima programa [`analiza_omp.cpp`](analiza_omp.cpp):
- [ANALIZA_OMP.md](ANALIZA_OMP.md): Amdahlov zakon i Karp–Flattova metrika za v5 → v5-omp, propusnost RAM-a, takt procesora i provjera koda prema zamkama iz laboratorijske vježbe 2;
- [RASPORED_OMP.md](RASPORED_OMP.md): static, dynamic (chunk 1–32) i guided za join i particionisanje, na ravnomjernim i neravnomjernim particijama.

Ukratko: serijski dio je 0,05% (Amdahl bi dao 15,9×), ali particionisanje je ograničeno propusnošću RAM-a i ne ubrzava se preko ~2,7×. Najviše što ovaj računar dopušta za ovaj algoritam je ~3,9×.

## 8. Radix lanac OpenMP (verzija 7 u više niti)

Naziv u prikazu: **v7-omp**. Fajl: [`radix_omp.hpp`](radix_omp.hpp) (`particionisi_omp`, `join_particija_lanac_omp`). Postoji samo kao VTune program `v8_radix_lanac_omp.exe`. Broj niti se bira sa `OMP_NUM_THREADS`, a podrazumijevano je 16 (sve logičke jezgre i7-11800H: 8 jezgri, svaka sa 2 niti, hyperthreading).

Verzija 8 je verzija 7 kojoj su obje faze paralelizovane OpenMP-om.

**1. Particionisanje (`particionisi_omp`).** Sve niti pišu u isti izlazni niz. Kad bi koristile zajedničke brojače, morale bi se sinhronizovati za svaki red (atomici). Zato:

1. Ulaz se dijeli na T uzastopnih komada, po jedan za svaku nit. **Svaka nit broji svoj komad u svoj histogram** (sa 4 niza brojača, kao u v7), bez atomika i bez dijeljenih brojača.
2. **Prefiksni zbir računa jedna nit** (`#pragma omp single`). Ide po particijama p, pa po nitima t: `poz[t][p] = pocetak[p] + zbir hist[t'][p] za t' < t`. Tako svaka nit unaprijed dobija svoj dio svake particije.
3. **Svaka nit raspoređuje svoj komad** na svoje pozicije (unrolling po 4). Dvije niti nikad ne pišu na isto mjesto.

Sve je u jednoj paralelnoj regiji: histogram, `#pragma omp barrier`, prefiks u `single` (sa implicitnim barrierom na kraju), pa raspodjela. Komadi su uzastopni, a unutar particije nit t piše prije niti t + 1, pa je **izlaz bajt po bajt isti kao kod sekvencijalnog particionisanja**. Brojači svake niti su zaokruženi na 8 `size_t` i poravnati na 64 B, da dvije niti ne pišu u istu keš liniju (*false sharing*).

**2. Join po particijama (`join_particija_lanac_omp`).** Particije su nezavisne. Niti ih uzimaju jednu po jednu (`schedule(dynamic)`, jer su particije različite veličine), svaka nit ima svoju `LanacTabela`, a `broj_redova` i `checksum` se sabiraju sa `reduction(+)` na lokalnim `uint64_t` varijablama. Zbir je uint64, pa redoslijed niti ne mijenja rezultat.

**MSVC:** `/openmp` je OpenMP 2.0, pa je indeks `omp for` petlje `long long` (ne `size_t`), a `reduction` ide na lokalne varijable (ne na član strukture). OpenMP se dodaje samo za v8–v11 (`/openmp`, `-fopenmp`); v1–v7 se prevode kao ranije. GCC zbog `-static` treba MSYS2 paket `mingw-w64-ucrt-x86_64-libgomp`; tada exe traži samo sistemske DLL-ove i radi izvan MSYS2 terminala.

**Ispravnost:** [`test_omp.cpp`](test_omp.cpp) poredi `particionisi_omp` sa `particionisi_u` (`memcmp` na `redovi` i `pocetak`, iste veličine kao `test_unroll.cpp`, uključujući manje od broja niti, B = 0–14, 1/2/3/4/8/16 niti) i `join_particija_lanac_omp` sa `join_particija_lanac`. Isto se provjerava i za particionisanje verzija 9–11. Sa svim verzijama je to 4320 od 4320 testova isto (3960 za particionisanje i 360 za join), sa oba kompajlera.

**Skaliranje** (R = 1 M, S = 10 M, medijana 5 naizmjeničnih pokretanja po 3 s, na struji, ms po joinu; u zagradi ubrzanje prema v7):

| niti | GCC, B = 8 | GCC, B = 10 | MSVC, B = 8 | MSVC, B = 10 |
|---|---|---|---|---|
| v7 (1 nit, bez OpenMP-a) | 46,8 | 52,8 | 47,6 | 54,3 |
| 1 | 47,7 (0,98×) | 52,7 (1,00×) | 49,3 (0,97×) | 56,7 (0,96×) |
| 2 | 25,9 (1,81×) | 28,1 (1,88×) | 27,1 (1,76×) | 29,2 (1,86×) |
| 4 | 17,5 (2,67×) | 17,7 (2,98×) | 17,0 (2,80×) | 18,0 (3,02×) |
| 8 | **15,6 (3,00×)** | **15,3 (3,45×)** | **14,3 (3,33×)** | 15,4 (3,53×) |
| 16 | 15,6 (3,00×) | 16,1 (3,28×) | 14,4 (3,31×) | **15,3 (3,55×)** |

Sirovi podaci: [`docs/vrijeme_omp_sirovo.csv`](docs/vrijeme_omp_sirovo.csv), medijane i ubrzanja i prema v8 sa 1 niti: [`docs/vrijeme_omp_tigerlake.csv`](docs/vrijeme_omp_tigerlake.csv). v8 sa 1 niti je 0–4% sporija od v7 (trošak OpenMP regija i barriera), pa su ubrzanja prema njoj 0–4% veća.

**Po fazama** (`test_omp.exe faze`, minimum 20 mjerenja, B = 8, ms; [`docs/faze_omp_tigerlake.csv`](docs/faze_omp_tigerlake.csv)):

| niti | GCC particionisanje | GCC join | MSVC particionisanje | MSVC join |
|---|---|---|---|---|
| v7 | 33,5 | 14,6 | 31,2 | 14,6 |
| 1 | 31,7 | 13,8 | 31,3 | 14,4 |
| 2 | 19,1 | 7,5 | 17,1 | 7,0 |
| 4 | 14,1 | 5,9 | 11,3 | 3,8 |
| 8 | 11,6 | 3,5 | 11,2 | 2,2 |
| 16 | 11,6 (2,7×) | 2,3 (**6,0×**) | 11,1 (2,8×) | 2,3 (6,3×) |

**Šta pokazuje:**

- **Particionisanje prestaje skalirati već na 4 niti**, na ~11–14 ms. Jedan prolaz particionisanja čita i piše ~90 MB (11 M redova po 8 B). Sa prolazom za histogram i čitanjem odredišnih linija prije upisa, to je ~260–350 MB za ~11,5 ms, odnosno ~23–30 GB/s. To je blizu praktične propusnosti dvokanalnog DDR4-3200 (teoretski 51 GB/s). VTune to potvrđuje: sa 16 niti je DRAM Bound 17–19% (v7: 3%), a "Memory Bandwidth" 47–54% ciklusa. **Usko grlo je propusnost memorije, ne broj jezgri.**
- **Join po particijama skalira do kraja**, ~6× sa 16 niti. Tabela particije stane u keš, pa niti rade nezavisno.
- **Hyperthreading (8 → 16 niti)** ne pomaže particionisanju: memorija je već zasićena, a druga nit na istoj jezgri samo čeka istu memoriju. Joinu kod GCC-a pomaže (3,5 → 2,3 ms), jer druga nit koristi jezgru dok prva čeka promašaj keša; kod MSVC-a je razlika u ovom mjerenju bila u šumu. Ukupno je 8 → 16 niti bez razlike (±0,5 ms), jer particionisanje čini ~80% vremena.
- **Ukupno ubrzanje je ~3–3,5×** na 8 jezgri. Određuje ga particionisanje (Amdahlov zakon + propusnost memorije), ne join.
- U VTune-u v8 ima Bad Speculation 8–12%, a v7 0–1%. Vjerovatan uzrok je aktivno čekanje niti na barrierima (OpenMP niti se vrte u petlji dok čekaju), ali to nisam posebno provjerio.

## 9. Radix lanac OpenMP + SIMD (verzija 8 sa vektorizovanim hashom)

Naziv u prikazu: **v7-omp-simd**. Fajl: [`radix_omp.hpp`](radix_omp.hpp) (`particije_bloka`, `bucketi_bloka`, `LanacTabelaSimd`, `particionisi_omp_simd`, `join_particija_lanac_omp_simd`). Postoji samo kao VTune program `v9_radix_lanac_omp_simd.exe`. v5–v8 su nepromijenjene.

**Ideja.** Histogram, scatter i ubacivanje u lanac se ne mogu direktno vektorizovati: više redova u istom SIMD paketu može ići u isti brojač ili bucket (konflikt). Zato se svaka takva petlja dijeli na dva dijela, po blokovima od 256 redova:

```
1) SIMD petlja (#pragma omp simd):  dio[j] = key[j] & maska                         (particionisanje)
                                    b[j]   = (key[j] >> B) * 2654435761 & maska      (build i probe)
2) obična petlja:                   koristi dio[j] / b[j]: brojanje, upis, lanac, probe
```

Hash je isti kao u `LanacTabela::bucket`, pa su i lanci isti. Računa se 32-bitnim množenjem umjesto 64-bitnog: maska je manja od 2^32, a donjih 32 bita proizvoda su isti. SSE4.1/AVX2 imaju vektorsko 32-bitno množenje, a 64-bitno nemaju.

**Prevođenje.** MSVC podržava `#pragma omp simd` samo uz `/openmp:experimental`, a sa običnim `/openmp` (v8, isti fajl) javlja grešku C7660. Zato je pragma u makrou `OMP_SIMD`, koji je za MSVC aktivan samo uz `/DRJ_OMP_SIMD`; `build.bat` za v9 dodaje `/openmp:experimental /DRJ_OMP_SIMD`. GCC: `-fopenmp`.

**Vektorizacija je uspjela, sa oba kompajlera i bez AVX2:**

| petlja | GCC (`-fopt-info-vec`, `bin/gcc/obj/v9_*.vec.txt`) | MSVC (`/Qvec-report:2`, `bin\obj\v9_*.log`) |
|---|---|---|
| `particije_bloka` (`radix_omp.hpp:180`) | loop vectorized using 16 byte vectors | C5001: Omp simd loop vectorized |
| `bucketi_bloka` (`radix_omp.hpp:189`) | loop vectorized using 16 byte vectors | C5001: Omp simd loop vectorized |

Petlje koje koriste izračunate vrijednosti (brojanje, scatter, lanac, probe) nisu vektorizovane, kao što je i očekivano (MSVC: razlozi 500/501/502/1106/1200, GCC: "unsupported control flow" i slično).

**Rezultat: v9 nije brža od v8.** Ms po joinu, medijana 5 naizmjeničnih pokretanja ([`docs/vrijeme_simd_tigerlake.csv`](docs/vrijeme_simd_tigerlake.csv)):

| | 1 nit | 8 niti | 16 niti |
|---|---|---|---|
| GCC, B = 8: v8 → v9 | 50,1 → 62,6 (+25%) | 15,9 → 17,1 (+7%) | 16,8 → 16,8 |
| GCC, B = 10 | 54,6 → 64,6 (+18%) | 16,9 → 17,5 (+4%) | 16,9 → 17,4 (+3%) |
| MSVC, B = 8 | 50,6 → 58,4 (+15%) | 15,9 → 15,9 | 16,1 → 15,8 (−2%) |
| MSVC, B = 10 | 57,9 → 59,1 (+2%) | 16,7 → 16,4 (−2%) | 16,6 → 16,5 |

Po fazama (1 nit, B = 8, ms; [`docs/faze_omp_tigerlake.csv`](docs/faze_omp_tigerlake.csv)):

| | particionisanje v8 → v9 | join v8 → v9 |
|---|---|---|
| GCC | 31,7 → 35,3 (+11%) | 13,8 → **21,9 (+59%)** |
| MSVC | 31,3 → 35,8 (+14%) | 14,4 → 15,5 (+8%) |

Sa 8–16 niti je particionisanje v9 jednako ili do ~8% brže (GCC 11,6 → 11,1; MSVC 11,2 → 10,3 ms), a join kod GCC-a ostaje sporiji (2,3 → 3,1 ms).

**Zašto:**

- **Vektorizovan je dio posla koji nije bio usko grlo.** `key & maska` je jedna instrukcija, a hash jedno množenje. Vrijeme odlazi na nasumične upise u particije i na obilazak lanaca, a to se ne može vektorizovati.
- **v9 dodaje posao.** Svaki ključ se čita dva puta, a međurezultat se upisuje u niz `dio[]` / `b[]` i ponovo čita. VTune: GCC v9 izvršava 42,6 instrukcija po redu, a v8 37,4 (+14%); MSVC 43,9 prema 35,3 (+24%).
- **Join kod GCC-a je posebno sporiji (+59% sa 1 niti)**, a kod MSVC-a samo +8%. Pošto je kod isti, razlika je u tome kako GCC prevodi probe po blokovima. Tačan uzrok nisam utvrdio.
- **Sa više niti razlike nestaju**, jer sve niti čekaju memoriju: dodatne instrukcije tada ne koštaju, jer bi procesor ionako čekao.

Pouka je ista kao kod v6: vektorizacija pomaže kad je računanje usko grlo, a ovdje je usko grlo pristup memoriji.

## 10. i 11. Radix lanac pool OpenMP (v5-omp i v5-omp-simd)

Nazivi u prikazu: **v5-omp** (verzija 10) i **v5-omp-simd** (verzija 11). Fajl: [`radix_omp.hpp`](radix_omp.hpp) (`particionisi_pool_omp`, `particionisi_pool_omp_simd`). Postoje samo kao VTune programi `v10_radix_lanac_pool_omp.exe` i `v11_radix_lanac_pool_omp_simd.exe`. v1–v9 su nepromijenjene.

**Pitanje.** Unrolling (v7) daje procesoru više nezavisnog posla, pa jedna nit manje čeka na lanac „učitaj brojač → povećaj → upiši”. Sa jednom niti je to donijelo 2–4%. Sa 16 niti particionisanje čeka propusnost RAM-a (vidi [v7-omp](#8-radix-lanac-openmp-verzija-7-u-više-niti)), pa bi ta prednost trebala nestati. Ako nestane, jednostavnija verzija 5 je jednako dobra polazna tačka za paralelizaciju.

**Šta je promijenjeno.** v5-omp je v7-omp sa particionisanjem kao u verziji 5. Struktura je ista: svaka nit broji svoj komad u svoj histogram, jedna nit računa prefiksni zbir (`omp single`), pa svaka nit raspoređuje svoj komad. Razlika je samo u petljama:

```
v7-omp:  4 niza brojača po niti, 4 reda po iteraciji (particionisi_u4)
v5-omp:  1 niz brojača po niti, 1 red po iteraciji   (particionisi_u)
         histogram:  moj[particija(key)]++
         raspodjela: out[poz[particija(key)]++] = red
```

v5-omp-simd je v7-omp-simd sa istom promjenom: particije bloka od 256 redova računa ista SIMD petlja (`particije_bloka`), a brojanje i raspodjela idu red po red, bez unrollinga. Join po particijama je u v5-omp isti kao u v7-omp, a u v5-omp-simd isti kao u v7-omp-simd. Prevođenje je kao za v8 i v9 (`/openmp`, odnosno `/openmp:experimental /DRJ_OMP_SIMD`; GCC `-fopenmp`). Vektorizacija SIMD petlji (`radix_omp.hpp:180` i `:189`) je i u v11 potvrđena sa oba kompajlera.

**Ispravnost:** [`test_omp.cpp`](test_omp.cpp) poredi i `particionisi_pool_omp` i `particionisi_pool_omp_simd` sa `particionisi_u` (`memcmp`, iste veličine, B = 0–14, 1/2/3/4/8/16 niti). Izlaz je bajt po bajt isti, kao kod v8 i v9 (ukupno 4320 od 4320 testova, oba kompajlera).

**Vrijeme po joinu** (16 niti, B = 8, medijana 5 naizmjeničnih pokretanja po 3 s, na struji, 15. 12.; svih 22 programa u istoj sesiji, [`docs/vrijeme_svih_tigerlake.csv`](docs/vrijeme_svih_tigerlake.csv); u zagradi raspon):

| | v7-omp | v7-omp-simd | v5-omp | v5-omp-simd |
|---|---|---|---|---|
| GCC | 14,4 (14,0–15,3) | 14,4 (14,2–14,7) | 14,0 (14,0–14,4) | 14,4 (14,3–15,1) |
| MSVC | 14,1 (13,6–15,2) | 13,5 (13,5–14,0) | 13,8 (13,6–13,9) | 13,7 (13,5–14,2) |

Sve četiri paralelne verzije su unutar ~1 ms, a rasponi se preklapaju. Zato su v7-omp i v5-omp dodatno poređene u **30 naizmjeničnih krugova** (16 niti, B = 8, 3 s po pokretanju; [`docs/vrijeme_v5omp_v7omp_30krugova.csv`](docs/vrijeme_v5omp_v7omp_30krugova.csv)):

| | v7-omp, medijana | v5-omp, medijana | brža v5-omp | brža v7-omp | isto (na 0,1 ms) |
|---|---|---|---|---|---|
| GCC | 14,0 ms | 14,0 ms | 10 krugova | 5 | 15 |
| MSVC | 13,6 ms | 13,6 ms | 6 | 12 | 12 |

Ni u jednom kompajleru razlika nije značajna (test znakova, p ≈ 25–30%), a smjer je kod GCC-a i MSVC-a suprotan. Krugovi 15–17 su bili poremećeni (16–19 ms, za obje verzije); bez njih su medijane GCC 14,10 prema 14,09 ms i MSVC 13,80 prema 13,65 ms (v7-omp prema v5-omp). Poređenja radi: kod sekvencijalnih v5 i v7 je ista vrsta mjerenja dala v7 bržu u 24–26 od 30 krugova.

**Po fazama** (`test_omp.exe faze`, minimum 20 mjerenja, B = 8, ms; [`docs/faze_v5omp_tigerlake.csv`](docs/faze_v5omp_tigerlake.csv)). Mjereno je na kraju duge sesije, pa su particionisanja sa 8–16 niti kod GCC-a sporija nego 8. 12. (14–15 prema 11,6 ms). Porediti treba samo unutar tabele:

| niti | GCC v7-omp: part. / join | GCC v5-omp: part. / join | MSVC v7-omp: part. / join | MSVC v5-omp: part. / join |
|---|---|---|---|---|
| 1 | 31,1 / 14,0 | 33,3 / 14,2 | 30,6 / 14,4 | 32,0 / 14,4 |
| 8 | 15,0 / 3,8 | 14,7 / 3,5 | 11,1 / 2,9 | 11,2 / 2,9 |
| 16 | 14,4 / 2,7 | 12,6 / 2,5 | 11,3 / 2,3 | 11,1 / 2,3 |

- **Sa 1 niti** je particionisanje bez unrollinga 5–7% sporije, kao i kod sekvencijalnih verzija (u istoj sesiji v5 33,7 prema v7 31,9 ms kod GCC-a, 32,2 prema 30,5 kod MSVC-a).
- **Sa 8–16 niti** razlike nema (ili je v5-omp malo brža), jer sve niti čekaju memoriju i dodatni nezavisni posao iz unrollinga nema gdje da se iskoristi.
- Mjerenja sa 2 i 4 niti nisu prikazana: u ovoj sesiji su bila nestabilna. Ista verzija je u ponovljenim pokretanjima davala dvije grupe vremena. Npr. particionisanje GCC v7-omp je trajalo 18,8 ms sa 2 niti i 18,7 ms sa 4 niti, a 8. 12. je trajalo 19,1 i 14,1 ms. Vjerovatan uzrok je raspored niti po jezgrama (dvije niti na istoj fizičkoj jezgri) ili parkiranje jezgri, ali to nisam provjerio. Pouzdana tabela skaliranja je za v7-omp u [sekciji 8](#8-radix-lanac-openmp-verzija-7-u-više-niti).

**VTune** (16 niti, B = 8, profilisano 15. 12.; cijele tabele u [Profiliranju u VTune-u](#profiliranje-u-vtune-u)):

| | instrukcije/red | CPI | Retiring | DRAM Bound | Store Bound |
|---|---|---|---|---|---|
| GCC v7-omp | 37,4 | 1,958 | 18,2% | 19,4% | 15,7% |
| GCC v5-omp | 41,2 | 1,808 | 20,5% | 18,5% | 14,0% |
| GCC v7-omp-simd | 42,6 | 1,773 | 22,6% | 26,3% | 31,1% |
| GCC v5-omp-simd | 47,7 | 1,594 | 24,0% | 23,8% | 29,9% |
| MSVC v7-omp | 35,3 | 1,828 | 21,2% | 17,1% | 12,9% |
| MSVC v5-omp | 51,0 | 1,626 | 25,6% | 16,5% | 11,1% |
| MSVC v7-omp-simd | 43,9 | 1,837 | 23,3% | 19,3% | 24,6% |
| MSVC v5-omp-simd | 49,1 | 1,667 | 24,8% | 19,3% | 25,0% |

- **Usko grlo je i bez unrollinga memorija.** DRAM Bound je kod v5-omp 16,5–18,5%, isto kao kod v7-omp (sekvencijalne verzije: 1–3%).
- **v5-omp izvršava više instrukcija, a radi jednako brzo.** GCC 41,2 prema 37,4 po redu, MSVC 51,0 prema 35,3, ali uz bolji CPI (1,6–1,8 prema 1,8–2,0). Dodatne instrukcije se izvrše dok procesor ionako čeka memoriju.
- **Instrukcije po redu u više niti nisu čist rad algoritma.** Niti koje čekaju na barrieru OpenMP-a se vrte u petlji, a VTune broji i te instrukcije. Sekvencijalno je razlika manja (v5 prema v7: GCC 37,6 prema 36,7, MSVC 47,8 prema 41,4), pa je dio razlike vjerovatno čekanje niti. To nisam posebno provjerio.
- **SIMD verzije imaju veći Store Bound** (25–31% prema 11–16%), i sa i bez unrollinga. Vjerovatno zbog upisa međurezultata u niz `dio[]` (nije provjereno).
- Prvo VTune pokretanje za MSVC v5-omp imalo je MUX pouzdanost 0,737 i nemoguće vrijednosti (95% slotova Bad Speculation), pa je ponovljeno (MUX 0,997). Ostala tri pokretanja imaju MUX 0,989–0,992.

**Zaključak: u paralelnoj verziji prednost unrollinga nestaje.** v5-omp i v7-omp su jednako brze sa oba kompajlera (razlika ispod 1%, bez dosljednog smjera u 30 krugova), a isto važi za SIMD varijante. Sa jednom niti je particionisanje ograničeno latencijom, pa unrolling pomaže. Sa 8–16 niti je ograničeno propusnošću memorije, a nju unrolling ne mijenja. Za paralelnu verziju je zato važnije da memorija za particije bude zauzeta unaprijed (pool iz verzije 5) nego kako je napisana petlja.

## Pregled slabosti po verzijama

| Slabost | naivni | radix čvorovi | radix lanac | radix CSR | radix lanac pool | radix lanac opt | radix lanac unroll | v7-omp | v7-omp-simd | v5-omp | v5-omp-simd |
|---|---|---|---|---|---|---|---|---|---|---|---|
| [1] čvorovi sa `new` | ima | ima | – | – | – | – | – | – | – | – | – |
| [2] kopija reda + pokazivač | ima | ima | – | djelimično (kopija, bez pokazivača) | – | – | – | – | – | – | – |
| [3] `%` umjesto `&` | ima | ima | – | – | – | – | – | – | – | – | – |
| [4] broj bucketa = n | ima | ima | ima | ima | ima | ima | ima | ima | ima | ima | ima |
| [5] obilazak lanca | ima | ima | ima | – | ima | ima | ima | ima | ima | ima | ima |
| [6] nova tabela po particiji | (jedna tabela) | ima | – | – | – | – | – | – | – | – | – |
| nova memorija za particije u svakom pokretanju | (nema particija) | ima | ima | ima | – | – | – | – | – | – | – |
| upis na 2^B stranica pri particionisanju (DTLB) | (nema particija) | ima | ima | ima | ima | – | ima | ima | ima | ima | ima |
| propusnost memorije ograničava particionisanje u više niti | (jedna nit) | (jedna nit) | (jedna nit) | (jedna nit) | (jedna nit) | (jedna nit) | (jedna nit) | ima | ima | ima | ima |

## Rezultati

Verzije 1–5, izmjerene programom [`main.cpp`](main.cpp). i7-11800H (8 jezgara; L1d 48 KB i L2 1,25 MB po jezgru, L3 24 MB), WSL2, jedna nit, medijana 10 mjerenja. Sve brojke u ovoj i sljedećoj sekciji (uključujući DuckDB) su iz jednog uzastopnog pokretanja. Prikazana je najbolja vrijednost B za svaku radix verziju. Faza 1 je kod naivnog build, a kod radix verzija particionisanje R i S. Faza 2 je kod naivnog probe, a kod radix verzija join po particijama.

**R = 1 M, S = 10 M**

| verzija | faza 1 | faza 2 | ukupno | ubrzanje | LLC promašaji/red |
|---|---|---|---|---|---|
| naivni | 23,6 ms | 142,3 ms | 165,9 ms | 1,00× | 1,18 |
| radix čvorovi (B=6) | 43,4 ms | 51,4 ms | 94,7 ms | 1,75× | 0,21 |
| radix lanac (B=6) | 42,1 ms | 17,6 ms | 59,6 ms | 2,78× | 0,20 |
| radix CSR (B=6) | 43,5 ms | 24,8 ms | 68,3 ms | 2,43× | 0,22 |
| radix lanac pool (B=6) | 21,1 ms | 17,5 ms | 38,7 ms | 4,29× | 0,18 |

**R = 4 M, S = 16 M**

| verzija | faza 1 | faza 2 | ukupno | ubrzanje | LLC promašaji/red |
|---|---|---|---|---|---|
| naivni | 178,9 ms | 345,9 ms | 524,9 ms | 1,00× | 2,20 |
| radix čvorovi (B=8) | 92,9 ms | 143,9 ms | 236,7 ms | 2,22× | 0,29 |
| radix lanac (B=6) | 72,5 ms | 39,7 ms | 112,2 ms | 4,68× | 0,20 |
| radix CSR (B=6) | 77,2 ms | 61,8 ms | 139,0 ms | 3,78× | 0,24 |
| radix lanac pool (B=6) | 41,2 ms | 41,0 ms | 82,2 ms | 6,39× | 0,20 |

Mašina je između pokretanja programa dosta varirala (naivni 1 M: od ~160 do ~380 ms), pa apsolutna vremena iz različitih pokretanja nisu uporediva. Omjere treba gledati unutar iste tabele.

## Profiliranje u VTune-u

Svaka verzija se prevodi u svoj program (`v1_naivni.exe` … `v11_radix_lanac_pool_omp_simd.exe`, iz [`vtune_main.cpp`](vtune_main.cpp)), koji 3 s ponavlja samo svoj join. Generisanje podataka je isključeno ITT pauzom, pa VTune mjeri samo join. Analiza je Microarchitecture Exploration, i7-11800H (Tiger Lake H), R = 1 M, S = 10 M, B = 8. Profilisano je sa oba kompajlera: GCC 16.2 (-O2) i MSVC 19.44 (/O2).

- Sažeci: [`docs/gcc/`](docs/gcc/) i [`docs/msvc/`](docs/msvc/) (`v1_naivni_summary.txt` … `v11_radix_lanac_pool_omp_simd_summary.txt`), sa CSV-om metrika u svakom folderu
- Screenshotovi (GCC): [`docs/v1.png`](docs/v1.png) … [`docs/v6.png`](docs/v6.png)
- Vizuelno poređenje: [`docs/vtune_poredjenje.html`](docs/vtune_poredjenje.html) (otvara se dvoklikom; prekidač GCC / MSVC). Ima tri grafa vremena: sekvencijalne verzije v1–v7, v7 sa njenim paralelizacijama i v5 sa njenim paralelizacijama.

**GCC.** v1–v6 su profilisani 17. 11., v7–v9 8. 12., a v10 i v11 15. 12. Paralelne verzije rade u 16 niti (vidi napomenu ispod tabela).

| verzija | ms po joinu | CPI | instrukcije/red | Retiring | Memory Bound | DRAM Bound | Store Bound | Bad Speculation |
|---|---|---|---|---|---|---|---|---|
| v1 naivni | 228,3 | 1,212 | 72,1 | 17,7% | 62,5% | 59,0% | 0,1% | 0,0% |
| v2 radix čvorovi | 106,2 | 0,459 | 91,4 | 44,3% | 19,0% | 0,9% | 13,2% | 4,4% |
| v3 radix lanac | 61,3 | 0,567 | 43,7 | 34,1% | 34,1% | 1,5% | 29,3% | 2,1% |
| v4 radix CSR | 67,1 | 0,488 | 55,3 | 35,9% | 27,8% | 1,4% | 25,7% | 9,4% |
| v5 radix lanac pool | 45,4 | 0,478 | 37,6 | 46,2% | 38,5% | 1,1% | 19,6% | 0,0% |
| v6 radix lanac opt | 48,1 | 0,425 | 44,7 | 45,0% | 20,5% | 1,1% | 6,4% | 18,0% |
| v7 radix lanac unroll | 46,4* | 0,548 | 36,7 | 35,7% | 39,5% | 3,2% | 28,8% | 1,1% |
| v7-omp (v8, 16 niti) | 14,4** | 1,958 | 37,4 | 18,2% | 50,7% | 19,4% | 15,7% | 7,8% |
| v7-omp-simd (v9, 16 niti) | 14,4** | 1,773 | 42,6 | 22,6% | 45,4% | 26,3% | 31,1% | 0,6% |
| v5-omp (v10, 16 niti) | 14,0** | 1,808 | 41,2 | 20,5% | 52,9% | 18,5% | 14,0% | 1,6% |
| v5-omp-simd (v11, 16 niti) | 14,4** | 1,594 | 47,7 | 24,0% | 43,1% | 23,8% | 29,9% | 2,7% |

\* Vrijeme za v7 je iz mjerenja od 8. 12. (tabela ispod). U tom mjerenju je v5 imala 47,3 ms, pa v7 treba porediti s tim brojem, a ne sa 45,4.

\** Vrijeme za paralelne verzije je iz zajedničkog mjerenja svih 22 programa od 15. 12. (tabela ispod).

**MSVC.** v1–v9 su profilisani 8. 12., a v10 i v11 15. 12., na struji, u režimu Best performance.

| verzija | ms po joinu | CPI | instrukcije/red | Retiring | Memory Bound | DRAM Bound | Store Bound | Bad Speculation |
|---|---|---|---|---|---|---|---|---|
| v1 naivni | 268,8 | 1,414 | 84,9 | 14,5% | 67,8% | 69,0% | 0,3% | 1,5% |
| v2 radix čvorovi | 109,4 | 0,433 | 106,8 | 50,4% | 18,7% | 2,0% | 14,0% | 0,0% |
| v3 radix lanac | 62,8 | 0,503 | 51,9 | 39,2% | 31,6% | 2,3% | 23,6% | 0,6% |
| v4 radix CSR | 68,1 | 0,514 | 55,5 | 43,2% | 34,6% | 2,2% | 23,8% | 0,0% |
| v5 radix lanac pool | 48,9 | 0,423 | 47,8 | 46,4% | 29,4% | 2,1% | 27,7% | 0,0% |
| v6 radix lanac opt | 50,5 | 0,422 | 50,6 | 43,8% | 21,0% | 1,5% | 1,0% | 18,7% |
| v7 radix lanac unroll | 47,4 | 0,489 | 41,4 | 42,1% | 33,0% | 2,8% | 28,6% | 1,3% |
| v7-omp (v8, 16 niti) | 14,1** | 1,828 | 35,3 | 21,2% | 43,3% | 17,1% | 12,9% | 11,8% |
| v7-omp-simd (v9, 16 niti) | 13,5** | 1,837 | 43,9 | 23,3% | 41,6% | 19,3% | 24,6% | 2,0% |
| v5-omp (v10, 16 niti) | 13,8** | 1,626 | 51,0 | 25,6% | 43,3% | 16,5% | 11,1% | 1,2% |
| v5-omp-simd (v11, 16 niti) | 13,7** | 1,667 | 49,1 | 24,8% | 40,2% | 19,3% | 25,0% | 2,3% |

**Vrijeme po joinu, GCC prema MSVC**, oba izmjerena 8. 12. u istoj sesiji: medijana 5 naizmjeničnih pokretanja po 3 s, bez VTune-a, na struji ([`docs/vrijeme_gcc_msvc_tigerlake.csv`](docs/vrijeme_gcc_msvc_tigerlake.csv), sva pokretanja u [`docs/vrijeme_gcc_msvc_sirovo.csv`](docs/vrijeme_gcc_msvc_sirovo.csv)):

| | v1 | v2 | v3 | v4 | v5 | v6 | v7 |
|---|---|---|---|---|---|---|---|
| GCC | 263,0 | 109,7 | 65,8 | 69,6 | 47,3 | 49,6 | **46,4** |
| MSVC | 268,8 | 109,4 | 62,8 | 68,1 | 48,9 | 50,5 | **47,4** |

Nakon dodavanja v10 i v11 svih 22 programa (11 verzija, oba kompajlera) je ponovo izmjereno u jednoj sesiji, 15. 12. ([`docs/vrijeme_svih_tigerlake.csv`](docs/vrijeme_svih_tigerlake.csv), sirovo u [`docs/vrijeme_svih_sirovo.csv`](docs/vrijeme_svih_sirovo.csv); ta mjerenja koristi i [`docs/vtune_poredjenje.html`](docs/vtune_poredjenje.html)). Ranije mjerenje 18 programa (8. 12.) je zamijenjeno ovim i ostaje u git historiji.

Sekvencijalne verzije (ms po joinu, medijana 5 naizmjeničnih pokretanja):

| | v1 | v2 | v3 | v4 | v5 | v6 | v7 |
|---|---|---|---|---|---|---|---|
| GCC | 233,3 | 106,9 | 63,1 | 68,5 | 45,6 | 47,5 | **45,4** |
| MSVC | 250,2 | 105,8 | 61,8 | 68,1 | 46,9 | 49,1 | **45,2** |

Paralelne verzije (16 niti; u zagradi ubrzanje prema v7 iz iste sesije):

| | v7-omp (v8) | v7-omp-simd (v9) | v5-omp (v10) | v5-omp-simd (v11) |
|---|---|---|---|---|
| GCC | 14,4 (3,2×) | 14,4 (3,2×) | **14,0 (3,2×)** | 14,4 (3,2×) |
| MSVC | 14,1 (3,2×) | **13,5 (3,3×)** | 13,8 (3,3×) | 13,7 (3,3×) |

U ovoj sesiji je v7 bila najbrža sekvencijalna verzija sa oba kompajlera, a razlika prema v5 (0,4% kod GCC-a, 4% kod MSVC-a) je u granicama šuma 5 pokretanja. U ranijoj sesiji od 8. 12. je GCC v7 čak bila sporija od v5 (49,1 prema 46,8 ms). Razlika v5/v7 od 2–4% je zato potvrđena tek sa 30 krugova (vidi [verziju 7](#7-radix-lanac-unroll-particionisanje-sa-unrollingom-po-4-reda)). Četiri paralelne verzije su unutar 1 ms jedna od druge, a „najbrža” se razlikuje po kompajleru, pa među njima nema pobjednika (vidi [v5-omp i v5-omp-simd](#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd)).

Vrijeme po joinu u GCC tabeli za v1–v6 je iz posebnog pokretanja bez VTune-a od 17. 11. Instrukcije po redu su Instructions Retired podijeljene brojem joinova i brojem redova (11 M). Za MSVC i GCC v7–v11 je broj joinova iz samog VTune pokretanja, a za GCC v1–v6 iz posebnog pokretanja, pa su ti približni (±5%) ([`docs/vtune_ponavljanja.csv`](docs/vtune_ponavljanja.csv)). Retiring, Bad Speculation i Memory Bound su % pipeline slotova, a DRAM i Store Bound % ciklusa.

**Napomena za paralelne verzije (16 niti):** VTune sabira Clockticks i Instructions Retired svih niti. CPI i ukupni Clockticks zato nisu uporedivi sa v1–v7: uključuju vrijeme svih 16 niti, od kojih po dvije dijele jezgru i sve čekaju istu memoriju. Zato je CPI ~1,6–2,0, iako je program ~3,2× brži od v7. Instrukcije po redu su samo približno uporedive: uključuju i instrukcije niti koje se vrte u petlji dok čekaju na barrieru OpenMP-a. Zato v5-omp kod MSVC-a ima 51,0 instrukcija po redu, a sekvencijalna v5 47,8 (vidi [v5-omp](#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd)).

Prvo MSVC profiliranje je urađeno na bateriji: procesor je radio na ~1,5 GHz (5–8 milijardi ciklusa za ~3,9 s, umjesto ~13 milijardi za ~3,3 s), a naivni join je trajao 505 ms. Zato je ponovljeno na struji. Za VTune poređenja računar mora biti na struji i u istom režimu napajanja.

**Šta pokazuje:**

1. **Naivni čeka na RAM.** 59% ciklusa je DRAM Bound i CPI je 1,2. Sve radix verzije spuštaju DRAM Bound na ~1%, jer tabela particije stane u keš.
2. **Kod radix verzija usko grlo postaje upis pri particionisanju.** Store Bound je 20–29%, skoro sve zbog DTLB-a (upis na 256 stranica istovremeno). To je bio razlog za verziju 6.
3. **Radix čvorovi imaju dobar CPI (0,46), a spori su.** Izvršavaju najviše instrukcija po redu (91), zbog `new`/`delete` za svaki čvor. CPI sam po sebi ne govori koja je verzija brža.
4. **Verzija 6 rješava DTLB, ali plaća grananjem.** Store Bound pada na 6% (MSVC: 1%), ali Bad Speculation raste na 18–19% i instrukcija po redu ima više (vidi [verziju 6](#6-radix-lanac-opt-write-combining-baferi)). Isto je sa oba kompajlera.
5. **Verzija 7 je najbrža jednonitna verzija, sa oba kompajlera.** Ima najmanje instrukcija po redu, iako joj je CPI lošiji (vidi [verziju 7](#7-radix-lanac-unroll-particionisanje-sa-unrollingom-po-4-reda)).
6. **GCC i MSVC su skoro izjednačeni.** Razlike u vremenu su 0–5%, bez pravila: GCC je brži za v1, v5, v6 i v7, a MSVC za v3 i v4. MSVC izvršava do ~30% više instrukcija u radix verzijama (osim v4, gdje je isto) (v5: 47,8 prema 37,6 po redu), ali ima bolji CPI (0,42 prema 0,48), pa to nadoknadi. Opet: broj instrukcija i CPI se moraju gledati zajedno.
7. **U više niti usko grlo postaje RAM.** Sve četiri paralelne verzije sa 16 niti imaju DRAM Bound 16–26% (v7: ~3%), a "Memory Bandwidth" je kod v7-omp 47–54% ciklusa. Niti čekaju propusnost memorije (vidi [v7-omp](#8-radix-lanac-openmp-verzija-7-u-više-niti)).
8. **SIMD (v7-omp-simd, v5-omp-simd) dodaje instrukcije bez dobitka.** 42,6–49,1 instrukcija po redu prema 35,3–37,4 kod v7-omp, a vrijeme je isto (vidi [v7-omp-simd](#9-radix-lanac-openmp--simd-verzija-8-sa-vektorizovanim-hashom)). Store Bound je kod SIMD varijanti 25–31%, a kod ostalih 11–16%.
9. **Bez unrollinga (v5-omp) se izvršava više instrukcija uz bolji CPI, a vrijeme je isto.** GCC 41,2 prema 37,4, MSVC 51,0 prema 35,3 instrukcija po redu; CPI 1,6–1,8 prema 1,8–2,0 (vidi [v5-omp](#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd)).

CPI 0,25 je teoretski minimum za ovaj procesor (4 instrukcije po ciklusu). Za join, koji je po prirodi ograničen memorijom, CPI ~0,4–0,5 je dobar rezultat.

## Poređenje sa DuckDB-om

Kao industrijska referenca isti join je izvršen u [DuckDB](https://duckdb.org)-u (verzija 2.0.0), skriptom [`duckdb_join.py`](duckdb_join.py). Podaci imaju istu raspodjelu (ne iste redove, jer se `std::mt19937` ne može ponoviti u SQL-u), a rezultat se provjerava istim checksum-om. DuckDB izvršava upit u svom C++ motoru; Python je samo omotač i dodaje ~0,2 ms po upitu.

DuckDB-ovo vrijeme uključuje i posao oko joina (čitanje tabela, cjevovod operatora, agregaciju). Zato skript mjeri i **isti upit bez joina**, a razlika je **procjena samog joina**, koja je najbliža koloni „ukupno“ iz naših tabela.

**Jedna nit** (fer poređenje sa našim sekvencijalnim verzijama):

| | 1 M / 10 M | 4 M / 16 M |
|---|---|---|
| DuckDB: join upit | 80,8 ms | 893,6 ms |
| DuckDB: isti upit bez joina | 31,4 ms | 50,6 ms |
| **DuckDB: procjena samog joina** | **49,4 ms** | **843,1 ms** |
| naš naivni | 165,9 ms | 524,9 ms |
| **naš radix lanac (B=6)** | **59,6 ms** | **112,2 ms** |
| naš radix lanac pool (B=6) | 38,7 ms | 82,2 ms |

**Osam niti** (DuckDB-ov uobičajeni režim; cilj za paralelnu verziju):

| | 1 M / 10 M | 4 M / 16 M |
|---|---|---|
| DuckDB: join upit | 23,1 ms | 211,5 ms |
| DuckDB: procjena samog joina | 17,7 ms | 201,4 ms |

**Šta pokazuje:**

1. **Na 1 M DuckDB je malo brži.** Njegov join (~49 ms) je ~1,2× brži od našeg najboljeg za jedan join (radix lanac, 60 ms). Njegova hash tabela tu još stane u keš, a probe je vektorizovan (blokovi od ~2000 redova), pa dobro skriva čekanje na memoriju.
2. **Na 4 M DuckDB naglo uspori.** 4× više redova R, a join je ~17× sporiji (49 → 843 ms), i sporiji je čak i od našeg naivnog. Hash tabela za cijelu R više ne stane u keš, a probe strana se ne particioniše. Naš radix lanac je tu **~7,5× brži**. Upravo ovaj problem radix join rješava.
3. **Posao oko joina je mali** (31–51 ms sa jednom niti), pa razlika na 4 M nije posljedica toga što DuckDB radi više posla, nego samog joina.
4. **Sa 8 niti** DuckDB na 4 M (201 ms) i dalje je sporiji od našeg radix lanca sa **jednom** niti (112 ms). Na 1 M je sa 8 niti ~3,4× brži od nas (18 prema 60 ms). To je realan cilj za paralelnu verziju.

**Napomene za tumačenje:**
- DuckDB je opšta baza: radi sa bilo kojim tipovima, NULL vrijednostima i upitima. Naš kod je specijalizovan za ovaj jedan slučaj (`uint32_t` ključevi, rezultat se samo broji i sabira). Pošteno je reći da je *specijalizovan radix join za ovaj slučaj brži od opšte baze kad tabela ne stane u keš*, a ne da je brži od DuckDB-a općenito.
- Prema DuckDB-ovom dizajnu (rad *Saving Private Hash Join*, VLDB 2025), njegovo radix particionisanje služi prvenstveno za joinove veće od RAM-a i za paralelni build, a ne da particije stanu u keš. Kad sve stane u memoriju, join se ponaša kao join bez particionisanja, sa jednom tabelom za cijelu build stranu. To objašnjava pad performansi na 4 M.

## Poređenje sa Balkesenovim radix joinom (ETH Zürich)

Akademska referenca za radix join je implementacija Cagrija Balkesena (ETH Zürich, rad *Main-Memory Hash Joins on Multi-Core CPUs: Tuning to the Underlying Hardware*, ICDE 2013). Korišten je fork [mars-research/vldb13-eth-hashjoin](https://github.com/mars-research/vldb13-eth-hashjoin), algoritam PRO (parallel radix join optimized) sa jednom niti.

Uslovi: sve u WSL2 na i7-11800H, isti GCC 15.2 i isti flagovi (`-O3 -msse4.2`) za oba koda, 8-bajtni redovi (`--disable-key8B`), R = 1 M, S = 10 M. Njegov podrazumijevani broj radix bita (18, u 2 prolaza) je podešen za 128 M redova, pa su isprobane kombinacije 8, 10, 12 i 14 bita u 1 i 2 prolaza. Najbolja je, kao i kod nas, B = 8 u jednom prolazu.

Balkesen mjeri jedno pokretanje, a privremene bafere za particije ne popunjava prije mjerenja, pa njegovo vrijeme uključuje page faultove. Zato postoje dva poređenja:

| | ms po joinu |
|---|---|
| **Hladno** (page faultovi ulaze u vrijeme) | |
| Balkesen PRO, B = 8, 1 prolaz (medijana 5 pokretanja) | **56,5** |
| naš radix lanac (v3), B = 8 | 71,0 |
| **Zagrijano** (memorija za particije popunjena prije mjerenja) | |
| Balkesen PRO, B = 8, 1 prolaz, uz `memset` u `alloc_aligned` (medijana 7) | **42,9** |
| naš radix lanac pool (v5), B = 8 | 47,6 |
| naš radix lanac opt (v6), B = 8 | 49,5 |

Za zagrijano mjerenje je u Balkesenov kod dodan jedan `memset` u `alloc_aligned`, koji se izvršava prije početka mjerenja. Bez toga poređenje sa v5 ne bi bilo pošteno.

**Šta pokazuje:** Balkesenov kod je ~10% brži od naše najbolje verzije zagrijano, a ~25% hladno. Algoritam joina po particijama (`bucket_chaining_join`) je praktično isti kao naš radix lanac. Razlike su sitne:

- hash je samo `(key & MASK) >> B`, bez množenja (radi samo zato što su ključevi gusti; sa slučajnim ključevima bi raspodjela bila loša, a naš multiplikativni hash ne bi);
- join samo broji parove, a naš sabira i checksum;
- particionisanje radi nad sirovim nizovima.

Write-combining (`--enable-swwc-part`) i prefetch su u njegovom kodu po zadanom isključeni, što se slaže s našim nalazom iz verzije 6 da se za ovu veličinu ne isplate.

## Ključni zaključci

1. **Particionisanje rješava keš problem.** LLC promašaji padaju sa 1,2–2,2 na ~0,2 po redu, jer tabela particije stane u keš. Radix čvorovi su 1,8–2,2× brži od naivnog, i to sa istom, sporom tabelom.
2. **Struktura hash tabele je sljedeće usko grlo.** Nizovi umjesto čvorova (verzija 3) ubrzavaju join po particijama 2,9× na 1 M (51 → 18 ms) i 4,5× na 4 M (177 → 40 ms), uz B = 6.
3. **Popravka slabosti nije automatski ubrzanje.** Radix CSR ima 15–20% brži probe, ali 4–5× skuplji build, pa ukupno nije brži od radix lanac. Na našim podacima su lanci savršeni (tačno jedan red po probe-u), pa uklanjanje lanca malo donosi. Isplatilo bi se uz duže lance, npr. sa duplikatima ključeva u R.
4. **Kad se jedna faza ubrza, druga postaje usko grlo.** Nakon verzije 3 particionisanje je ~70% vremena, a pola od toga su page faultovi zbog nove memorije. Kad je memorija već zauzeta (verzija 5), particionisanje je ~2× brže, a ukupno 4,3× na 1 M i 6,4× na 4 M prema naivnom. To važi za proces koji izvršava mnogo joinova i ponovo koristi memoriju, kao baza sa memorijskim poolom. Za jedan, izolovan join verzija 5 traje kao verzija 3, pa je tada najbrža **radix lanac** (2,8× na 1 M i 4,7× na 4 M).
5. **Broj particija je kompromis.** Više particija daje manje tabele, ali skuplje particionisanje, jer se istovremeno piše na 2^B mjesta. Najbolje je B = 6–8.
6. **Slabost [4] se na ovim podacima ne vidi.** Gusti ključevi daju savršenu raspodjelu po bucketima. Efekat bi se vidio tek sa slučajnim ključevima.
7. **Industrijska baza potvrđuje problem.** DuckDB sa jednom niti je na 1 M malo brži od našeg najboljeg joina, ali na 4 M, kad mu hash tabela ne stane u keš, uspori ~17× i postaje ~7,5× sporiji od radix lanca. I sa 8 niti je na 4 M sporiji od našeg radix lanca sa jednom niti.
8. **Uklanjanje uskog grla koje pokaže profiler ne znači automatski ubrzanje.** Verzija 6 spušta Store Bound sa 20% na 6%, ali dodaje pogrešno predviđene skokove i ~19% više instrukcija, pa je ~5% sporija od verzije 5. Write-combining se isplati tek od B ≈ 11. Brzinu treba mjeriti u vremenu po joinu, a VTune metrike služe da objasne zašto je neka verzija brža.
9. **Akademska referenca je blizu.** Balkesenov radix join (ETH Zürich) je sa jednom niti ~10% brži od naše verzije 5. Algoritam je isti, a razlika je u sitnim stvarima (hash bez množenja, bez checksum-a).
10. **Efekat mikrooptimizacije zavisi od procesora i od B.** Unrolling particionisanja po 4 reda (verzija 7) je na Xeon serveru ubrzao raspodjelu ~20% pri B = 8. Na i7-11800H particionisanje ubrzava samo 3–6% pri B = 6–8, a pri B = 4 ga usporava 14–18%. Ukupno je v7 2–4% brža od v5 i najbrža je jednonitna verzija sa oba kompajlera (GCC 46,4 ms, MSVC 47,4 ms). Tako mala razlika se vidi tek u ponovljenim, naizmjeničnim mjerenjima: 3 pokretanja je nisu pokazala.
11. **Kompajler malo mijenja.** GCC i MSVC daju vremena unutar 5% za sve verzije, iako MSVC izvršava i do ~30% više instrukcija. Za mjerenja je važnije stanje računara: na bateriji je isti program bio ~1,7× sporiji.
12. **Više niti pomaže, ali ga ograničava memorija.** Paralelne verzije (OpenMP, 8–16 niti) su ~3–3,5× brže od v7 (16 niti, 15. 12.: 13,5–14,4 ms) i najbrže su u projektu. Join po particijama skalira ~6×, ali particionisanje prestaje skalirati već na 4 niti (~2,7×), jer potroši propusnost RAM-a. Hyperthreading (8 → 16 niti) ukupno ne donosi ništa.
13. **Vektorizacija pomaže samo kad je računanje usko grlo.** Verzija 9 vektorizuje računanje particija i hasha (oba kompajlera to potvrđuju), ali nije brža: sa jednom niti je 2–25% sporija, a sa 8–16 niti jednaka v8. Vrijeme odlazi na nasumične upise i obilazak lanaca, a SIMD verzija dodaje ~14–24% instrukcija. Isto važi za v5-omp-simd prema v5-omp.
14. **Mikrooptimizacija iz jedne niti ne mora preživjeti paralelizaciju.** Unrolling particionisanja ubrzava jednonitnu verziju 2–4% (v7 prema v5), ali u paralelnoj verziji prednost nestaje: v5-omp i v7-omp su jednako brze (30 naizmjeničnih krugova: GCC 14,0 prema 14,0 ms, MSVC 13,6 prema 13,6 ms, bez dosljednog pobjednika). Sa jednom niti particionisanje ograničava latencija, a sa 8–16 niti propusnost memorije, koju unrolling ne mijenja. Važnije je da je memorija za particije zauzeta unaprijed (pool), a to imaju obje verzije.
15. **Paralelno ubrzanje ograničava memorija, a ne serijski kod.** Kod v5-omp se u jednoj niti izvršava samo 0,05% vremena, pa bi Amdahlov zakon dao 15,9× sa 16 niti, a izmjereno je 3,2–3,4×. Particionisanje (69% vremena) staje na ~2,7× već sa 4 niti, jer RAM daje najviše ~45–50 GB/s pri čitanju. Join po particijama skalira ~5,8×, a čisto računanje na ovom procesoru ~7,5×. U kodu nema zamki iz vježbe (atomic, false sharing, regija u petlji, nova memorija); svaka od njih bi ga usporila 1,6× do 175×. Za join je `schedule(dynamic)` najviše ~7% iza `static` kod ravnomjernih particija, a kod neravnomjernih je 2,4–5,5× brži. Na većim skupovima (do 25M/250M, 2,2 GB) ubrzanje uz najbolji B ostaje 3,2–3,9×, jer je i najmanji skup već veći od L3. Detalji su u [ANALIZA_OMP.md](ANALIZA_OMP.md) i [RASPORED_OMP.md](RASPORED_OMP.md).
