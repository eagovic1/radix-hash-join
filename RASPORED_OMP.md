# Raspoređivanje iteracija u v5-omp: static, dynamic, guided

Eksperimentalno poređenje rasporeda iteracija (`schedule`) za obje faze paralelnog radix joina. Odgovara na pitanje zašto particionisanje koristi statičku podjelu, a join po particijama `schedule(dynamic)`. Širu analizu paralelizacije (Amdahl, propusnost, zamke iz vježbe) sadrži [ANALIZA_OMP.md](ANALIZA_OMP.md).

## Rasporedi (primjer 8 iz vježbe)

| raspored | kako dijeli iteracije |
|---|---|
| `static` | unaprijed, na T jednakih uzastopnih komada (nit t dobija t-ti komad) |
| `static, k` | unaprijed, komadi od k iteracija, redom nitima (kružno: 0, 1, …, T−1, 0, 1, …) |
| `dynamic, k` | tokom rada: nit koja završi uzima sljedećih k iteracija (zajednički brojač); `dynamic` = `dynamic, 1` |
| `guided, k` | tokom rada, ali komadi se smanjuju: otprilike preostalo / T, ne manje od k |

**U v5-omp (i v7-omp):**
- **Particionisanje** ([`particionisi_pool_omp`](radix_omp.hpp)) dijeli ulaz ručno na T uzastopnih komada (`od = n·t/T`, `doo = n·(t+1)/T`), što je isto što i `static`. Histogram niti t opisuje upravo njen komad, pa raspodjela mora obraditi isti komad. Zato se tu drugi raspored ne može uključiti samo promjenom `schedule`.
- **Join po particijama** ([`join_particija_lanac_omp`](radix_omp.hpp)) koristi `#pragma omp for schedule(dynamic)` nad 256 particija.

## Postavka mjerenja

Program [`analiza_omp.cpp`](analiza_omp.cpp), modovi `raspored` (21 krug) i `raspored_part` (14 krugova). Svaka konfiguracija se u svakom krugu mjeri 7 puta i uzima se medijana. U tabelama je medijana krugova, a sirovi podaci i rasponi su u [`docs/analiza_omp/`](docs/analiza_omp/). Mjereno je sa 8 i 16 niti, R = 1 M, S = 10 M, B = 8 (256 particija), GCC 16.2 i MSVC 19.44, 15. 12., na struji.

Dva skupa podataka:
- **ravnomjerni** (kao u svim mjerenjima projekta): particije R imaju tačno 3906–3907 redova, a particije S 39 062 ± ~200;
- **neravnomjerni**: pola redova S ima ključ u particijama 0–15, pa je svaka od tih 16 particija ~17× veća od ostalih (3,3% prema 0,2% redova). Join posao particije je proporcionalan njenoj veličini, pa je to primjer 18 iz vježbe (neuravnoteženi CSR redovi) primijenjen na join. Teške particije su namjerno uzastopne (0–15): to je najgori slučaj za `static`.

Svaka varijanta daje isti rezultat (`analiza_omp.exe test`).

## 1. Join po particijama

Ms po joinu po particijama (bez particionisanja). U zagradi je, gdje je bitno, koliko je radila najsporija nit, a koliko prosječna.

**Ravnomjerne particije:**

| raspored | GCC, 8 niti | GCC, 16 niti | MSVC, 8 niti | MSVC, 16 niti |
|---|---|---|---|---|
| `static` | **2,20** | **2,21** | 4,68 (nit: max 4,66, prosjek 4,02) | **2,38** |
| `static, 1` | 2,33 | 2,40 | 4,66 | 2,51 |
| `dynamic, 1` (v5-omp) | 2,28 | 2,36 | 3,70 | 2,55 |
| `dynamic, 2` | 2,32 | 2,47 | 3,81 | 2,71 |
| `dynamic, 4` | 2,40 | 2,58 | 3,93 | 2,81 |
| `dynamic, 8` | 2,41 | 2,62 | 3,67 | 2,86 |
| `dynamic, 16` | 2,44 | 2,69 | **3,45** | 2,93 |
| `dynamic, 32` | 2,46 | **5,10** (max 4,99, prosjek 1,53) | 4,86 | **5,60** |
| `guided` | 2,45 | 2,57 | 4,36 | 2,88 |
| `guided, 4` | 2,52 | 2,72 | 4,38 | 3,07 |

**Neravnomjerne particije:**

| raspored | GCC, 8 niti | GCC, 16 niti | MSVC, 8 niti | MSVC, 16 niti |
|---|---|---|---|---|
| `static` | **7,94** (max 7,82, prosjek 1,99) | **8,05** (max 7,92, prosjek 1,57) | **8,63** | **14,55** (max 14,55, prosjek 2,18) |
| `static, 1` | 2,34 | 2,40 | 4,59 | 2,70 |
| `dynamic, 1` (v5-omp) | **2,24** | **2,31** | **3,54** | **2,65** |
| `dynamic, 2` | 2,25 | 2,42 | 3,69 | 2,81 |
| `dynamic, 4` | 2,28 | 3,12 | 4,43 | 4,88 |
| `dynamic, 8` | 4,24 | 5,11 | 7,43 | 8,24 |
| `dynamic, 16` | 7,98 | 8,62 | 9,65 | 15,42 |
| `dynamic, 32` | 7,75 | 8,69 | 10,86 | 16,37 |
| `guided` | 7,54 | 7,70 | 9,19 | 15,16 |
| `guided, 4` | 7,57 | 7,67 | 8,98 | 15,21 |

**Šta pokazuje:**

- **Sa ravnomjernim particijama je `static` najbrži**, ali samo 3–7% ispred `dynamic, 1` (GCC 2,21 prema 2,36 ms; MSVC 2,38 prema 2,55 ms sa 16 niti). Kad su sve particije iste veličine, `static` ne plaća ništa, a `dynamic` za svaku od 256 particija uzima sljedeću iz zajedničkog brojača.
- **Sa neravnomjernim particijama je `static` 2,4–5,5× sporiji od `dynamic, 1`.** Sa 16 niti nit 0 dobija particije 0–15, odnosno sve teške. Ona radi 7,9 ms (GCC), a prosječna nit 1,6 ms, i ostale niti je čekaju. To je primjer 18 iz vježbe: statička podjela po broju iteracija ne zna koliko je koja iteracija teška.
- **Veliki komadi gube prednost dinamičkog rasporeda.** `dynamic, 16` sa 16 niti daje opet svih 16 teških particija jednoj niti. `dynamic, 32` ima i sa ravnomjernim podacima samo 256 / 32 = 8 komada za 16 niti, pa polovina niti ne radi ništa (5,1 / 5,6 ms, a prosječna nit 1,5 ms).
- **`guided` je ovdje loš izbor.** Prvi komad je preostalo / T = 256 / 16 = 16 particija, pa prva nit opet uzima sve teške. `guided` pomaže kad je posao po iteraciji ujednačen ili se smanjuje prema kraju, a ovdje je težak posao na početku.
- **`static, 1` je dobar samo slučajno.** Kružna podjela razbaca uzastopne teške particije na različite niti. Kad bi teške bile npr. svaka 16. particija (0, 16, 32, …), `static, 1` bi ih sve dao niti 0. `dynamic, 1` ne zavisi od toga gdje su teške particije.
- **MSVC sa 8 niti: `dynamic` je brži i sa ravnomjernim particijama** (3,70 prema 4,68 ms). Prosječna nit sa `static` radi 4,02 ms, a sa 16 niti samo 2,27 ms, pa niti sa 8 niti očito nisu bile jednako brze. Vjerovatno su neke dijelile jezgru (hyperthreading), a to nisam provjerio. `dynamic` takvoj niti automatski da manje particija. Isti efekat je viđen i kod particionisanja (sljedeći odjeljak).

**Zaključak za join:** `schedule(dynamic)` (= `dynamic, 1`) nikad nije više od ~7% (~0,15 ms) iza najboljeg rasporeda. Kod neravnomjernih particija ili niti nejednake brzine je 1,3–5,5× brži od `static`. Pošto je join ~17% ukupnog vremena sa 16 niti, cijena tog osiguranja je ~1% ukupnog vremena. Zato join koristi `dynamic`.

Vrijednost k = 1 je dovoljna. Particija je velika (~39 000 redova S, ~2 µs sa 16 niti), pa jedno uzimanje iz zajedničkog brojača po particiji ništa ne košta. Veći k samo povećava rizik neravnoteže.

## 2. Particionisanje

Ručna statička podjela (v5-omp) poređena je sa podjelom ulaza na **256 blokova** (~39 000 redova S). Svaki blok ima svoj histogram, pa bilo koja nit može obraditi bilo koji blok, a obje petlje (histogram i raspodjela) koriste zadati `schedule`. Prefiksni zbir ide po particijama, pa po blokovima, pa je izlaz bajt po bajt isti kao kod `particionisi_u` (provjereno). Cijena: histogram je 256 × 256 brojača (512 KB) umjesto 16 × 256, a prefiks sabira 65 536 brojeva umjesto 4096.

Ms po particionisanju S (10 M redova). Redoslijed varijanti se u svakom krugu pomjera za jedno mjesto (mod `raspored_part`, 14 krugova):

| raspored | GCC 8 r | GCC 16 r | MSVC 8 r | MSVC 16 r | GCC 8 n | GCC 16 n | MSVC 8 n | MSVC 16 n |
|---|---|---|---|---|---|---|---|---|
| ručno, T komada (v5-omp) | 10,55 | 10,89 | 10,46 | **10,45** | 10,41 | 10,76 | **9,83** | 10,55 |
| blokovi, `static` | 10,80 | 11,16 | 10,54 | 10,57 | **9,98** | 10,48 | 10,05 | 10,51 |
| blokovi, `static, 1` | 10,40 | 10,66 | 10,75 | 10,64 | 10,02 | 10,47 | 10,17 | 10,71 |
| blokovi, `dynamic, 1` | **10,32** | **10,42** | 10,11 | 10,69 | **9,98** | **10,35** | **9,83** | **10,22** |
| blokovi, `dynamic, 4` | 10,34 | 10,70 | **10,05** | 10,48 | 10,06 | 10,56 | **9,70** | 10,55 |
| blokovi, `dynamic, 16` | 10,39 | 10,76 | 10,67 | 10,51 | 10,10 | 10,71 | 10,17 | 10,72 |
| blokovi, `guided` | 10,48 | 10,62 | 10,31 | 10,60 | 10,17 | 10,62 | 10,01 | 10,60 |

(r = ravnomjerni, n = neravnomjerni; raspon jedne konfiguracije kroz krugove je tipično ±0,5 ms)

**Šta pokazuje:**

- **Svi rasporedi su unutar ~0,8 ms (≤ 8%), a obično unutar 4%.** Razlike su manje od raspona jedne konfiguracije kroz krugove.
- **Neravnomjerni podaci ne kvare statičku podjelu.** Posao po redu ne zavisi od ključa (jedan `++` u histogramu, jedan upis u raspodjeli), pa T jednakih komada znači T jednakih poslova. Neravnomjerni podaci su čak malo brži, jer raspodjela piše uglavnom u 16 particija, pa ima manje aktivnih stranica (DTLB).
- **`dynamic, 1` po blokovima je kod GCC-a 2–4% brži od ručne podjele** u sva 4 slučaja. Kod MSVC-a je razlika od −2 do +3%, bez dosljednog smjera. Kad niti nisu jednako brze, `dynamic` sporijoj niti da manje blokova. Sa 16 niti je ta razlika mala (najsporija nit raspodjele 3% sporija od prosjeka, [ANALIZA_OMP.md](ANALIZA_OMP.md#3-provjera-koda-prema-zamkama-iz-vježbe)), pa je i dobitak mali.
- **Raspored ne može ukloniti glavno ograničenje.** Particionisanje je ograničeno propusnošću RAM-a ([ANALIZA_OMP.md](ANALIZA_OMP.md#2-gornje-granice-ovog-računara)), pa nijedan raspored ne spušta vrijeme ispod ~10 ms.

**Pouka o mjerenju.** U prvom mjerenju (mod `raspored`, uvijek isti redoslijed, ručna podjela mjerena prva, odmah poslije joina) blokovi sa `dynamic, 1` su bili 3–12% brži od ručne podjele u svih 8 kombinacija. Kad se redoslijed mijenjao po krugu, razlika je pala na 0–4%. Dio prve razlike je dakle bio posljedica redoslijeda mjerenja, a ne rasporeda. Oba mjerenja su u `docs/analiza_omp/sirovo.csv`.

**Zaključak za particionisanje:** ručna statička podjela je opravdana:
- najjednostavnija je, histogram je mali (T redova), a izlaz je isti kao kod sekvencijalne verzije;
- posao po redu je ujednačen, pa nema neravnoteže zbog podataka;
- dinamička podjela po blokovima bi kod GCC-a dala 2–4%, a kod MSVC-a ništa pouzdano.

Kada bi niti bile izrazito nejednake brzine (npr. procesor sa performance i efficiency jezgrama), dinamička podjela po blokovima bi imala više smisla.

## Sažetak izbora

| faza | izbor | zašto (izmjereno) |
|---|---|---|
| particionisanje | statički, T uzastopnih komada | isti posao po redu; svi rasporedi unutar ~4–7% (čak i sa neravnomjernim ključevima); najjednostavnija varijanta koja daje izlaz identičan sekvencijalnom |
| join po particijama | `schedule(dynamic)`, k = 1 | particije mogu biti različite veličine: kod neravnomjernih je `dynamic` 2,4–5,5× brži od `static`; kod ravnomjernih je najviše ~7% (~0,15 ms) sporiji; veliki komadi (k ≥ 8) i `guided` daju teške particije istoj niti |
