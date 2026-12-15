# Analiza paralelizacije: zašto v5-omp sa 16 niti daje samo ~3,2–3,4×

Analiza verzije 5 (radix lanac pool) i njene paralelizacije v5-omp (verzija 10, [`radix_omp.hpp`](radix_omp.hpp)): Amdahlov zakon, gornje granice računara i provjera koda prema zamkama iz laboratorijske vježbe 2 (OpenMP). Izbor rasporeda iteracija (static, dynamic, guided) je opisan posebno, u [RASPORED_OMP.md](RASPORED_OMP.md).

Mjerenja su iz programa [`analiza_omp.cpp`](analiza_omp.cpp). Svaka zamka iz vježbe ima u njemu namjerno lošiju varijantu v5-omp, da se izmjeri koliko bi koštala. Uslovi: i7-11800H (8 jezgri, 16 niti, L3 24 MB, dvokanalni DDR4-3200, teoretski 51,2 GB/s), Windows, na struji, režim Best performance, 15. 12. Ulaz je R = 1 M i S = 10 M redova, B = 8. Za svaki broj niti uzeta je medijana 15 naizmjeničnih krugova, a u svakom krugu medijana 5 poziva. Sva mjerenja su ponovljena sa GCC 16.2 (-O2 -fopenmp) i MSVC 19.44 (/O2 /openmp). Podaci su u [`docs/analiza_omp/`](docs/analiza_omp/): `sirovo.csv` sadrži sve krugove, a `sazetak.csv` medijane, minimume i maksimume.

```
bin/gcc/analiza_omp.exe test           # 205 provjera ispravnosti (sve varijante iz analize)
bin/gcc/analiza_omp.exe faze 15        # Amdahl: v5 i v5-omp po fazama, 1–16 niti
bin/gcc/analiza_omp.exe propusnost 10  # propusnost RAM-a i skaliranje čistog računanja
bin/gcc/analiza_omp.exe takt 5         # takt procesora po broju aktivnih niti
bin/gcc/analiza_omp.exe region 10      # cijena parallel / barrier / single
bin/gcc/analiza_omp.exe zamke 7        # zamke iz vježbe kao namjerno lošije varijante
bin/gcc/analiza_omp.exe raspored 21    # static / dynamic / guided (RASPORED_OMP.md)
bash docs/analiza_omp/veliki_skupovi.sh # v5 i v5-omp-simd na većim skupovima (sekcija 5)
```

## Kratak odgovor

- **Uzrok nije serijski kod.** U jednoj niti se izvršava samo prefiksni zbir u `omp single` i alokacija od 32 KB: ukupno ≤ 0,02 ms od 45 ms (0,04%). Amdahlov zakon bi uz to dao 15,9× sa 16 niti, a izmjereno je 3,2× (GCC) i 3,4× (MSVC).
- **Particionisanje (69% vremena) ograničava propusnost RAM-a.** Prestaje se ubrzavati već na 4 niti, na ~2,7×. Histogram čita memoriju brzinom od ~40 GB/s, a raspodjela radi na ~82% brzine običnog kopiranja. Particionisanje sa 16 niti radi na ~84% donje granice koju postavlja memorija. Ni sa beskonačno niti particionisanje ne bi bilo brže od ~3,2×.
- **Join po particijama skalira ~5,8×.** To je blizu granice ovog procesora: čisto računanje bez memorije ubrzava 7,5–7,8× sa 16 niti, jer je 8 jezgri, hyperthreading dodaje malo, a takt pada sa 4,5 na 4,15 GHz.
- **Gornja granica za ovaj algoritam na ovom računaru je ~3,9×.** Postignuto je 3,2–3,4×, odnosno 83–87% te granice.
- **U kodu nema zamki iz vježbe.** Svaka je izmjerena kao namjerno lošija varijanta i bila bi 1,6× do 175× sporija. Jedini mjerljivi troškovi OpenMP-a su:
  - ~0,5 ms po joinu za regije i barriere kod GCC-a (libgomp na Windowsu), odnosno ~4%;
  - ~3% neravnoteže niti u statičkoj podjeli particionisanja.

## 1. Amdahlov zakon

Amdahlov zakon: ako je dio *s* vremena serijski, a ostatak (1 − *s*) se savršeno dijeli na *p* niti, ubrzanje je

```
S(p) = 1 / (s + (1 − s) / p)          maksimum za p → ∞: 1 / s
```

### 1.1 Koliki je serijski dio v5-omp

Izmjereno je direktno, vremenskim oznakama u kopiji `particionisi_pool_omp` (16 niti, ms po pozivu, medijana):

| dio koji radi jedna nit | GCC | MSVC |
|---|---|---|
| prefiksni zbir u `omp single` (P × T = 256 × 16 sabiranja), particionisanje S | ≤ 0,01 | 0,01 |
| prefiksni zbir, particionisanje R | ≤ 0,01 | 0,01 |
| alokacija histograma i `pocetak.assign` prije regije (S i R) | ≤ 0,01 | ≤ 0,02 |
| **ukupno serijski** | **≤ 0,02 ms** | **≤ 0,04 ms** |

Sekvencijalna v5 traje 45,1 ms (GCC), pa je *s* ≤ 0,04–0,09%. Amdahlov zakon tada predviđa:

| niti | 2 | 4 | 8 | 16 |
|---|---|---|---|---|
| Amdahl, s = 0,05% | 2,00× | 3,99× | 7,97× | 15,9× |
| izmjereno, GCC | 1,81× | 2,85× | 3,08× | 3,20× |
| izmjereno, MSVC | 1,84× | 2,99× | 3,45× | 3,37× |

**Serijski kod ne objašnjava ubrzanje od 3,2×.** Da je on uzrok, serijski dio bi morao biti ~27% vremena, a izmjereno je 0,05%.

### 1.2 Ubrzanje, efikasnost i Karp–Flatt metrika

Ubrzanje je mjereno prema v5-omp sa 1 niti, jer je to isti kod i isti prevod. U zagradi je ubrzanje prema sekvencijalnoj v5 bez OpenMP-a. Efikasnost je E = S / p. Karp–Flattova metrika e = (1/S − 1/p) / (1 − 1/p) je *eksperimentalno određen serijski dio*: kad bi samo serijski kod ograničavao ubrzanje, e bi bio isti za svaki p.

| niti | GCC ms | GCC ubrzanje | E | e | MSVC ms | MSVC ubrzanje | E | e |
|---|---|---|---|---|---|---|---|---|
| v5 (bez OpenMP-a) | 45,12 | – | | | 51,37 | – | | |
| 1 | 44,98 | 1,00 (1,00) | 1,00 | – | 45,54 | 1,00 (1,13) | 1,00 | – |
| 2 | 24,86 | 1,81 (1,82) | 0,90 | 0,105 | 24,76 | 1,84 (2,07) | 0,92 | 0,088 |
| 4 | 15,78 | 2,85 (2,86) | 0,71 | 0,134 | 15,22 | 2,99 (3,38) | 0,75 | 0,112 |
| 6 | 14,52 | 3,10 (3,11) | 0,52 | 0,187 | 13,21 | 3,45 (3,89) | 0,57 | 0,148 |
| 8 | 14,60 | 3,08 (3,09) | 0,39 | 0,228 | 13,18 | 3,45 (3,90) | 0,43 | 0,188 |
| 12 | 14,10 | 3,19 (3,20) | 0,27 | 0,251 | 13,13 | 3,47 (3,91) | 0,29 | 0,224 |
| 16 | 14,06 | **3,20 (3,21)** | 0,20 | 0,267 | 13,53 | **3,37 (3,80)** | 0,21 | 0,250 |

- **e raste sa 0,09–0,10 na 0,25–0,27.** Ono što koči ubrzanje raste sa brojem niti, pa nije fiksni serijski dio, nego otpor koji raste sa p. Ovdje je to zajednički resurs: sve niti dijele istu memorijsku sabirnicu.
- **Od 6 niti vrijeme stoji** (14–14,6 ms kod GCC-a, 13,1–13,5 ms kod MSVC-a).
- **Sekvencijalna v5 kod MSVC-a je u ovoj sesiji bila sporija** od v5-omp sa 1 niti (particionisanje S 34,1 ms prema 28,7 ms; raspon 29,3–35,3). Zato je osnova za ubrzanje v5-omp sa 1 niti. Prema sekvencijalnoj v5 MSVC bi imao 3,8×, ali taj broj je dijelom posljedica spore osnove.

### 1.3 Amdahl po fazama

Join se sastoji od tri dijela, a svaki skalira drugačije. Prošireni Amdahlov zakon sabira faze, svaku sa svojim ubrzanjem: T(p) = Σ Tᵢ(1) / Sᵢ(p). Particionisanje S je još podijeljeno na histogram (jedno čitanje S) i raspodjelu (čitanje S i upis u particije); za njih je dato vrijeme najsporije niti.

**GCC** (ms; u zagradi ubrzanje prema 1 niti):

| niti | particionisanje R | particionisanje S | – histogram | – raspodjela | join po particijama |
|---|---|---|---|---|---|
| 1 | 2,63 | 28,57 | 6,24 | 22,37 | 13,43 |
| 2 | 1,48 (1,8) | 15,91 (1,80) | 3,59 (1,7) | 12,21 (1,8) | 6,98 (1,92) |
| 4 | 1,02 (2,6) | 10,80 (2,65) | 2,30 (2,7) | 8,54 (2,6) | 3,78 (3,55) |
| 8 | 0,92 (2,9) | 10,45 (2,73) | 1,88 (3,3) | 8,22 (2,7) | 2,40 (5,60) |
| 16 | 0,73 (3,6) | 10,82 (2,64) | 1,96 (3,2) | 8,60 (2,6) | 2,32 (**5,79**) |

**MSVC:**

| niti | particionisanje R | particionisanje S | – histogram | – raspodjela | join po particijama |
|---|---|---|---|---|---|
| 1 | 2,65 | 28,68 | 6,41 | 22,16 | 13,86 |
| 2 | 1,44 (1,8) | 16,15 (1,78) | 3,61 (1,8) | 12,57 (1,8) | 6,95 (1,99) |
| 4 | 0,80 (3,3) | 10,60 (2,70) | 2,21 (2,9) | 8,38 (2,6) | 3,67 (3,77) |
| 8 | 0,55 (4,8) | 10,02 (2,86) | 1,99 (3,2) | 8,06 (2,7) | 2,38 (5,83) |
| 16 | 0,48 (5,5) | 10,43 (2,75) | 2,01 (3,2) | 8,43 (2,6) | 2,44 (**5,67**) |

- **Particionisanje S stoji od 4 niti, na ~2,7×.** Na 1 niti je 64% vremena, a na 16 niti 77%. Zajedno sa R je 82% vremena sa 16 niti.
- **Join po particijama skalira do kraja**, na ~5,7–5,8×.
- Zbir faza sa 16 niti je 13,87 ms (GCC), a cijeli join 14,06 ms. Razlika od ~0,2 ms je u granicama šuma, jer su faze i cijeli join mjereni u odvojenim pozivima. Cijena regija i barriera je već uključena u vrijeme svake faze (odjeljak 3, zamka 4).

**Šta bi bilo kad bi samo jedna faza bila bolja** (GCC, 16 niti, račun po formuli iznad):

| pretpostavka | vrijeme | ubrzanje |
|---|---|---|
| izmjereno | 14,06 ms | 3,2× |
| join savršeno, 16× | 31,2 / 2,7 + 13,4 / 16 = 12,4 ms | 3,6× |
| particionisanje skalira kao join (5,8×) | 31,2 / 5,8 + 2,3 = 7,7 ms | 5,8× |

**Usko grlo je particionisanje, ne join.** Ni savršen join ne bi dao više od 3,6×.

## 2. Gornje granice ovog računara

Koliko se uopšte može dobiti na ovom računaru, izmjereno bez joina (`analiza_omp.exe propusnost` i `takt`).

### 2.1 Propusnost RAM-a

Niz od 88 MB (11 M redova po 8 B, kao R + S zajedno), `omp parallel for schedule(static)`, GB/s:

| niti | GCC čitanje | GCC kopiranje (čitanje + upis) | MSVC čitanje | MSVC kopiranje |
|---|---|---|---|---|
| 1 | 15,8 | 19,7 | 16,0 | 21,5 |
| 2 | 30,4 | 24,9 | 32,1 | 30,8 |
| 4 | 44,2 | 25,8 | 46,9 | 35,1 |
| 8 | 45,8 | 24,4 | 49,2 | 36,5 |
| 16 | 44,5 | 22,7 | 49,6 | 37,4 |

- **Čitanje se zasiti već na 4 niti, na 45–50 GB/s**, odnosno 85–95% teoretskih 51,2 GB/s. Više niti ne može dobiti više podataka iz RAM-a.
- **Kopiranje kod GCC-a staje na ~25 GB/s korisnih podataka.** Običan upis prvo pročita keš liniju iz RAM-a (*read for ownership*), pa je stvarni promet ~1,5× veći (~35 GB/s). MSVC kopiranje doseže 37 GB/s. Vjerovatno je petlju zamijenio sa `memcpy`, koji za velike nizove piše zaobilazeći keš, bez čitanja linije prije upisa. To nisam provjeravao.
- Test samo upisa kod MSVC-a je dao 1,8 GB/s sa 1 niti, a ta brzina raste linearno sa brojem niti. To nije granica memorije, nego spor kod koji je MSVC napravio za tu petlju (uzrok nisam tražio). Zato nije u tabeli.

**Particionisanje S sa 16 niti u odnosu na te granice:**

| prolaz | podaci | vrijeme (GCC) | brzina | granica | iskorištenje |
|---|---|---|---|---|---|
| histogram: čita S | 80 MB | 1,96 ms | 40,8 GB/s | čitanje 44,5 GB/s | 92% |
| raspodjela: čita S, piše particije | 160 MB korisnih | 8,60 ms | 18,6 GB/s | kopiranje 22,7 GB/s | 82% |

Raspodjela je teža od kopiranja: ne piše uzastopno, nego na 256 mjesta istovremeno (DTLB, vidi [verziju 6](DOKUMENTACIJA.md#6-radix-lanac-opt-write-combining-baferi)). Granica je u tom smislu optimistična.

**Donja granica za particionisanje** (samo prenos podataka, GCC brzine): S = 80/44,5 + 160/22,7 = 8,85 ms, R = 0,88 ms, ukupno 9,7 ms. Izmjereno je 11,55 ms, odnosno 84% granice. **Particionisanje ni sa beskonačno niti ne može biti brže od 31,2 / 9,7 = 3,2× prema 1 niti**, osim ako prenosi manje bajtova (odjeljak 5).

### 2.2 Takt procesora

Svaka nit izvršava lanac `x = x * a + c` (4 ciklusa po iteraciji, jer svaka iteracija čeka prethodnu). Iz trajanja se dobija takt:

| aktivnih niti | 1 | 2 | 4 | 6 | 8 | 12 | 16 |
|---|---|---|---|---|---|---|---|
| GHz (GCC) | 4,45 | 4,54 | 4,46 | 4,34 | 4,20 | 4,17 | 4,15 |
| GHz (MSVC) | 4,45 | 4,54 | 4,46 | 4,39 | 4,26 | 4,20 | 4,14 |

Sa svim jezgrama takt pada ~8% (turbo za manje jezgri je viši). I savršeno paralelan program sa 8 niti zato dobija najviše ~7,4×, a ne 8×.

### 2.3 Skaliranje čistog računanja (primjer 14 iz vježbe)

`sqrt(x) + sin(x)` nad 1 M brojeva (8 MB, stane u keš), `schedule(static)`, isto kao `parallelTransform` u vježbi:

| niti | 1 | 2 | 4 | 6 | 8 | 12 | 16 |
|---|---|---|---|---|---|---|---|
| GCC ms | 5,62 | 2,90 | 1,52 | 1,08 | 0,93 | 0,95 | 0,75 |
| GCC ubrzanje | 1,00 | 1,94 | 3,70 | 5,18 | 6,08 | 5,90 | **7,51** |
| MSVC ubrzanje | 1,00 | 2,00 | 3,92 | 4,22 | 4,28 | 6,28 | **7,79** |

To je najviše što ovaj procesor daje za posao bez memorije: ~6× sa 8 niti i 7,5–7,8× sa 16. Iznad 8 niti dvije niti dijele jednu jezgru (hyperthreading), pa dodaju samo ~25%. MSVC sa 6 i 8 niti ima širok raspon (0,95–1,70 ms), pa su ta dva broja nepouzdana.

**Join po particijama (5,7–5,8×) postiže ~75% ove granice.** Tabela particije je u kešu, ali pri obilasku lanca ima i promašaja.

### 2.4 Granica za cijeli join

Particionisanje ≥ 9,7 ms (memorija) plus join ≥ 13,4 / 7,5 = 1,8 ms (procesor) daje ≥ 11,5 ms, odnosno **najviše ~3,9× na ovom računaru**. Izmjereno 3,2× (GCC) i 3,4× (MSVC) je **83–87% te granice**. Preostala razlika su regije i barrieri (kod GCC-a), neravnoteža niti i to što raspodjela nije čisto kopiranje.

## 3. Provjera koda prema zamkama iz vježbe

Za svaku zamku iz laboratorijske vježbe 2 provjereno je da li je ima u kodu v5-omp. Ako je nema, napravljena je namjerno lošija varijanta sa tom zamkom i izmjereno koliko bi koštala. Ispravnost svih varijanti provjerava `analiza_omp.exe test` (205 od 205 provjera, oba kompajlera). Vremena su za 16 niti, medijana 7 krugova, u formatu GCC / MSVC.

| # | zamka | primjer u vježbi | u v5-omp | mjerenje (16 niti, GCC / MSVC) |
|---|---|---|---|---|
| 1 | data race na zajedničkoj sumi | 6 (`wrongSum`) | **nema**: join koristi `reduction(+ : broj_redova, checksum)` na lokalnim varijablama, a pri particionisanju svaka nit piše samo na svoje pozicije | ispravnost: `test_omp` 4320/4320, `analiza_omp test` 205/205 |
| 2 | `atomic` / `critical` u petlji | 6, 7 | **nema** | join sa `#pragma omp atomic` za svaki par: **437 / 217 ms** umjesto 2,49 / 2,37 (175× / 92×). Zajednički histogram i pozicije sa `std::atomic`: **103 / 104 ms** umjesto 10,7 / 10,0 (9,7× / 10,4×) |
| 3 | false sharing | 15 (`CompactCounter` / `PaddedCounter`) | **nema**: red brojača svake niti je zaokružen na 64 B i poravnat (`poravnaj_64`), a join sabira u registrima (`reduction`) | isprepleteni histogram (`hist[p * T + t]`): **38,5 / 38,5 ms** umjesto 10,7 / 10,0 (3,6×); sa 8 niti 62 / 67 ms (6×). Brojači po niti jedan do drugog: **120 / 116 ms**, a poravnati na 64 B: 12,4 / 12,9 ms (~9,5×) |
| 4 | nova paralelna regija u petlji | 17 (Jacobi: `omp_for_po_iteraciji` prema `omp_jedan_tim`) | **nema u petlji**: 3 regije po joinu (particionisanje R, S i join) + 2 barriera i 2 `single` | cijena konstrukcija, tabela ispod: kod GCC-a ~0,5 ms po joinu (~4%), kod MSVC-a ~0,01 ms |
| 5 | serijski dio | Amdahl | prefiksni zbir u `single` i alokacija prije regije | ≤ 0,02 / 0,04 ms (odjeljak 1.1) |
| 6 | neravnoteža opterećenja | 8 (prosti brojevi), 18 (neravnomjerni CSR) | particionisanje: jednaki uzastopni komadi (static), join: `schedule(dynamic)` | najsporija prema prosječnoj niti: raspodjela 8,60 / 8,35 ms (3%), join 2,24 / 2,17 ms (3%); sa 12 niti raspodjela 9–11%. Vidi [RASPORED_OMP.md](RASPORED_OMP.md) |
| 7 | posao ograničen memorijom | 15 (redovi / kolone), 14 (mali N) | **da, glavni uzrok** | odjeljak 2.1 |
| 8 | nova memorija u svakom pozivu (serijska inicijalizacija, page faultovi) | – (povezano sa 15) | **nema**: baferi za particije su zauzeti jednom (pool iz v5) | nova memorija sa nulama (`vector::resize`): **27,3 / 27,5 ms** umjesto 10,7 / 10,0 (2,6×); nova memorija bez nula (`new Red[n]`, stranice se mapiraju pri upisu): 17,6 / 19,2 ms (1,6× / 1,9×) |
| 9 | hyperthreading kao prave jezgre | 2, 14 (`configureThreads`: 16 niti) | 16 niti = 8 jezgri × 2 | 8 → 16 niti: GCC 14,60 → 14,06 ms, MSVC 13,18 → 13,53 ms, bez dobitka |
| 10 | netačno mjerenje vremena | 2 (`omp_get_wtick`) | programi koriste `std::chrono::steady_clock` | `omp_get_wtime` kod GCC-a na Windowsu ima korak **1 ms** (`omp_get_wtick` = 0,001, i izmjereno), a kod MSVC-a 0,1 µs |

### Detalji pojedinih zamki

**2. `atomic` umjesto `reduction`.** Join ima 10 M parova, pa je to 20 M atomskih operacija na istoj keš liniji koju 16 niti otima jedna drugoj. Kod GCC-a je to 175× sporije, a kod MSVC-a 92× (MSVC-ov `omp atomic` je ovdje bio duplo brži). Zajednički histogram je problem iz istog razloga: 256 brojača dijele 32 keš linije, a sve niti pišu u njih.

**3. False sharing.** Kad su brojači particije p za svih 16 niti jedan do drugog (`hist[p * T + t]`), svaki `++` ide na liniju koju koristi još 7 niti. Particionisanje je tada 3,6× sporije sa 16 niti i 6× sa 8. V5-omp ima red brojača za svaku nit poravnat na 64 B (`korak` je višekratnik od 8 `size_t`, a `poravnaj_64` pomjera početak). Kod joina je razlika između susjednih i poravnatih brojača po niti ~9,5×. I poravnati atomski brojači su 5× sporiji od `reduction`, jer je atomska operacija skupa i bez false sharinga, pa join sabira u registrima.

Moguć ostatak false sharinga u v5-omp: u izlaznom nizu se dio particije p koji piše nit t završava tamo gdje počinje dio niti t + 1, pa najviše jedna keš linija na toj granici pripada dvjema nitima. To je najviše P × (T − 1) = 3840 linija od 1,25 M (0,3%). Nije posebno mjereno, ali je po procjeni zanemarivo.

**4. Cijena regija i barriera** (µs po konstrukciji, `analiza_omp.exe region`):

| niti | GCC `parallel` | GCC `barrier` | GCC `single` | MSVC `parallel` | MSVC `barrier` | MSVC `single` |
|---|---|---|---|---|---|---|
| 2 | 16,5 | 9,5 | 9,6 | 0,40 | 0,25 | 0,41 |
| 4 | 28,0 | 20,1 | 20,3 | 0,51 | 0,38 | 0,58 |
| 8 | 38,6 | 39,5 | 39,5 | 0,65 | 0,56 | 0,82 |
| 16 | 62,3 | 79,3 | 79,2 | 0,86 | 0,89 | 1,35 |

GCC-ov libgomp je na Windowsu ~70–90× sporiji od MSVC-ovog OpenMP-a. Jedan join ima 3 paralelne regije i 4 dodatna barriera (eksplicitni `barrier` i kraj `single` u svakom particionisanju). Kod GCC-a je to 3 × 62 + 4 × 79 ≈ 0,5 ms (~4% od 14 ms), a kod MSVC-a ~0,01 ms. To objašnjava dio razlike GCC 14,06 prema MSVC 13,53 ms sa 16 niti. `OMP_WAIT_POLICY=active` i `passive` kod GCC-a nisu promijenili ni cijenu barriera ni vrijeme joina (`docs/analiza_omp/`, mod `*_wait_*`). Primjer 17 iz vježbe (jedan tim za sve iteracije) bi ovdje uštedio najviše dvije regije, ~0,1 ms. To nije urađeno, jer su particionisanje i join odvojene funkcije koje se koriste i same.

**6. Neravnoteža.** Statička podjela daje svakoj niti isti broj redova, a posao po redu je isti, pa se neravnoteža javlja samo kad niti nisu jednako brze. Sa 16 niti najsporija nit raspodjele traje 3% duže od prosjeka. Sa 12 niti je razlika 9–11%: tada 4 jezgre imaju po dvije niti, a 4 jezgre po jednu, pa su niti na dijeljenim jezgrama sporije. Join koristi `dynamic`, pa se razlika ne nakuplja (3%). Poređenje rasporeda je u [RASPORED_OMP.md](RASPORED_OMP.md).

**8. Nova memorija u svakom pozivu.** `vector::resize` na novom vektoru upisuje nule u jednoj niti, prije paralelne regije. To je serijski dio od ~80 MB upisa, plus page fault za svaku stranicu, pa je particionisanje 2,6× sporije. Bez nula (`new Red[n]`) stranice se mapiraju tek pri upisu, u paralelnoj raspodjeli, pa je particionisanje 1,6–1,9× sporije: page faultovi koštaju i kad su paralelni. Zato su verzije sa novom memorijom u svakom pozivu (v2–v4) loše polazne tačke za paralelizaciju, a pool iz v5 je za paralelnu verziju još važniji nego za sekvencijalnu.

**10. Tajmer.** `omp_get_wtime` iz GCC-ovog libgomp-a na Windowsu vraća vrijeme u koracima od 1 ms. Vremena od 2–10 ms njime ispadaju kao 2,0002, 11,0002 i slično, pa su neupotrebljiva. Prva probna mjerenja u `analiza_omp.cpp` su zato imala pogrešne brojke, pa je tajmer zamijenjen sa `std::chrono::steady_clock` (kao `measureMedianBatch` u vježbi). Ostali programi u projektu (`vtune_main.cpp`, `test_omp.cpp`) su već koristili `steady_clock`.

## 4. Nestabilna mjerenja sa 2 i 4 niti

Sa 2 niti je GCC v5-omp u 15 krugova imao medijanu 24,9 ms, ali raspon 24,2–41,3 ms. U posebnom mjerenju sa `OMP_WAIT_POLICY` medijana je bila čak 39 ms. Isto se ranije vidjelo kod v7-omp (vidi [DOKUMENTACIJA.md](DOKUMENTACIJA.md#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd)). Vjerovatan uzrok je da Windows ponekad stavi obje niti na istu fizičku jezgru (hyperthreading), pa rade kao jedna. Vezivanje niti za jezgre (`OMP_PROC_BIND`, `OMP_PLACES`, primjer 15 ispisuje ta podešavanja) nije isprobano, a nisam provjerio ni da li ga libgomp i MSVC na Windowsu podržavaju. Za 8 i 16 niti problem ne postoji, jer su tada zauzete sve jezgre.

## 5. Veći skupovi podataka: da li ubrzanje raste sa veličinom posla

Pitanje: ako bi join trajao mnogo duže (npr. sekunde umjesto 14 ms), da li bi ubrzanje bilo primjetnije? Fiksni troškovi OpenMP-a (regije, barrieri, ~0,5 ms kod GCC-a) bi se tada razvukli na više posla. Ali kako je pokazano u sekcijama 1–2, oni nisu uzrok slabog ubrzanja, pa se nije očekivao veći skok.

Mjereni su v5 i v5-omp-simd (v11, 16 niti) na četiri veličine, od 1M/10M (88 MB ulaza) do 25M/250M (2,2 GB ulaza), za B = 8, 10 i 12 (i 13 za najveći skup). Svaki program se pokreće sa `<exe> N_R N_S B 2`, tj. ponavlja join 2 s i ispisuje prosjek. Tri naizmjenična kruga, oba kompajlera, medijana krugova. Uslovi kao gore (na struji, Best performance, Chrome zatvoren, kontrola v7 pri B = 8: 44,8–45,7 ms). Skripta: [`docs/analiza_omp/veliki_skupovi.sh`](docs/analiza_omp/veliki_skupovi.sh), podaci: [`docs/analiza_omp/veliki_skupovi.csv`](docs/analiza_omp/veliki_skupovi.csv).

### 5.1 Ubrzanje v5 → v5-omp-simd (GCC / MSVC)

| R / S | B = 8 | B = 10 | B = 12 | B = 13 |
|---|---|---|---|---|
| 1M / 10M | 3,28 / 3,38 | 3,54 / 3,89 | 4,68 / 4,88 | |
| 4M / 40M | 3,12 / 3,29 | 3,54 / 3,73 | 4,73 / 5,01 | |
| 10M / 100M | 3,19 / 3,28 | 3,64 / 3,77 | 4,61 / 4,90 | |
| 25M / 250M | 3,25 / 3,37 | 3,66 / 3,88 | 4,62 / 4,81 | 4,94 / 5,16 |

**Za isti B ubrzanje je skoro isto na svim veličinama.** 25 puta više podataka ne mijenja odnos: pri B = 8 ostaje 3,1–3,4×, pri B = 10 3,5–3,9×. Već najmanji skup (88 MB) je ~4× veći od L3 (24 MB), pa je i on ograničen propusnošću RAM-a. Veći skup samo duže traje, a usko grlo ostaje isto.

### 5.2 Veći B: veće ubrzanje, ali zbog sporije sekvencijalne verzije

Vrijeme po ulaznom redu (ns/red, GCC; MSVC je unutar ~5%):

| R / S | v5, B = 8 | v5, B = 10 | v5, B = 12 | v5, B = 13 | v11, B = 8 | v11, B = 10 | v11, B = 12 | v11, B = 13 |
|---|---|---|---|---|---|---|---|---|
| 1M / 10M | **4,29** | 4,56 | 6,73 | | 1,31 | **1,29** | 1,44 | |
| 4M / 40M | **4,34** | 4,77 | 6,75 | | 1,39 | **1,35** | 1,43 | |
| 10M / 100M | **4,78** | 5,03 | 6,90 | | 1,50 | **1,38** | 1,50 | |
| 25M / 250M | 5,86 | **5,18** | 7,17 | 9,18 | 1,80 | **1,41** | 1,55 | 1,86 |

Ubrzanje 4,6–5,2× pri B = 12–13 nije dobitak paralelizacije: v5 tada uspori za ~55% (raspodjela u 4096–8192 particija promašuje TLB i keš), a v11 samo za ~10%, jer svaka nit raspoređuje samo svoj dio, a promašaji se preklapaju. Takvo ubrzanje se mjeri u odnosu na lošiju sekvencijalnu verziju, pa nije pošteno.

### 5.3 Pošteno poređenje: najbolji B za svaku verziju

| R / S | v5 (najbolji B) | v5-omp-simd (najbolji B) | Ubrzanje GCC | Ubrzanje MSVC |
|---|---|---|---|---|
| 1M / 10M | 47,2 ms (B = 8) | 14,2 ms (B = 10) | 3,3× | 3,4× |
| 4M / 40M | 190,9 ms (B = 8) | 59,2 ms (B = 10) | 3,2× | 3,4× |
| 10M / 100M | 526,3 ms (B = 8) | 152,1 ms (B = 10) | 3,5× | 3,6× |
| 25M / 250M | 1425,3 ms (B = 10) | 389,1 ms (B = 10) | 3,7× | 3,9× |

(vremena za GCC; ubrzanje MSVC iz MSVC vremena)

Pošteno ubrzanje blago raste na najvećem skupu (~10%), i to zbog sekvencijalne verzije, a ne paralelizacije. Pri 25M i B = 8 jedna particija ima ~98 000 redova iz R. Njena `LanacTabela` (131 072 bucketa × 4 B, 98 000 × 4 B lanca, 98 000 × 8 B redova) zauzima ~1,7 MB i ne staje u L2 (1,25 MB po jezgri), pa se join pogorša u obje verzije (v5 5,86 ns/red, v11 1,80 ns/red). Kod 10M i B = 8 particija ima ~39 000 redova i tabela od ~0,7 MB staje u L2. Zato v5 na 25M sam prelazi na B = 10, a v5-omp-simd je najbolji pri B = 10 na svim veličinama.

**Zaključak:** veća količina posla ne pomaže, ubrzanje ostaje 3,2–3,9× jer ga ograničava propusnost RAM-a, a ne veličina posla ili fiksni troškovi OpenMP-a. Veličina podataka mijenja samo najbolji B: particija treba ostati dovoljno mala da njena tabela stane u L2.

## 6. Šta bi moglo dati više (nije urađeno)

Pošto particionisanje ograničava broj prenesenih bajtova, a ne broj niti, ubrzanje može doći samo od manjeg prometa:

- **Upis zaobilazeći keš** (*non-temporal stores*, `_mm_stream_si64`) uklanja čitanje linije prije upisa. Promet raspodjele bi pao sa ~240 na ~160 MB, što je do ~1/3 manje. To traži bafere od jedne keš linije po particiji, kao u [verziji 6](DOKUMENTACIJA.md#6-radix-lanac-opt-write-combining-baferi). Balkesenov radix join (ETH) ima tu opciju.
- **Jedan prolaz kroz S umjesto dva.** Histogram čita cijeli S samo da bi izračunao pozicije (~18% vremena particionisanja S sa 16 niti). Može se izbjeći baferima po particiji koji rastu po potrebi, ali to mijenja raspored memorije.
- **Manji redovi** (npr. komprimovani ključevi): manje bajtova po redu.
- Kod GCC-a, **jedan tim za cijeli join** (primjer 17): ~0,1–0,3 ms.

## Zaključak

1. Amdahlov zakon sa izmjerenim serijskim dijelom (0,05%) predviđa 15,9× sa 16 niti, a izmjereno je 3,2–3,4×. **Ubrzanje ne ograničava serijski kod.** Karp–Flattova metrika raste sa 0,09 na 0,27, što pokazuje otpor koji raste sa brojem niti.
2. **Particionisanje je ograničeno propusnošću RAM-a.** Prestaje se ubrzavati na 4 niti (~2,7×) i radi na ~84% donje granice koju postavlja memorija. Čini 69% vremena sa 1 niti i 82% sa 16, pa po Amdahlu po fazama određuje ukupno ubrzanje.
3. **Join po particijama skalira 5,7–5,8×**, što je ~75% onoga što ovaj procesor daje i čistom računanju (7,5–7,8×: 8 jezgri, hyperthreading, pad takta sa 4,5 na 4,15 GHz).
4. **Gornja granica na ovom računaru je ~3,9×.** v5-omp postiže 83–87% nje.
5. **U kodu nema zamki iz vježbe** (data race, `atomic`/`critical`, false sharing, regija u petlji, nova memorija po pozivu). Svaka od njih, izmjerena kao namjerno lošija varijanta, bila bi 1,6× do 175× sporija.
6. Mjerljivi troškovi OpenMP-a su mali: regije i barrieri ~4% kod GCC-a (libgomp na Windowsu, ~80 µs po barrieru), a ~0% kod MSVC-a. Neravnoteža statičke podjele je ~3% sa 16 niti.
7. **Veći skup podataka ne povećava ubrzanje.** Od 1M/10M do 25M/250M (2,2 GB) ubrzanje uz najbolji B ostaje 3,2–3,9×. Veći B daje prividno 5×, ali samo zato što je sekvencijalna verzija tada sporija. Veličina podataka mijenja samo najbolji B (sekcija 5).
