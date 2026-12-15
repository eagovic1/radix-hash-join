# radix-hash-join

Poređenje jedanaest verzija hash joina dvije tabele `R ⋈ S` po ključu (sedam jednonitnih i četiri višenitne, OpenMP). Program `main.cpp` izmjeri prvih pet na istim podacima, radix verzije za više vrijednosti broja bitova B, i ispiše tabelu sa vremenima i cache promašajima. Svih jedanaest se prevodi i u posebne programe za profiliranje u Intel VTune-u. Isti join se može pokrenuti i u [DuckDB](https://duckdb.org)-u kao industrijskoj referenci.

## Sadržaj

- [Jedanaest verzija](#jedanaest-verzija) · detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md)
- Pokretanje: [Linux](#linux) · [Windows](#windows) · [macOS](#macos-samo-vrijeme)
- [Poređenje sa DuckDB-om](#poređenje-sa-duckdb-om)
- [Profiliranje u Intel VTune-u](#profiliranje-u-intel-vtune-u-windows)
- Analiza paralelizacije: [ANALIZA_OMP.md](ANALIZA_OMP.md) (Amdahl, propusnost RAM-a, zamke OpenMP-a) · [RASPORED_OMP.md](RASPORED_OMP.md) (static / dynamic / guided)

## Jedanaest verzija

Naziv svake verzije je način joina + raspored hash tabele. Radix čvorovi, lanac i CSR imaju isto particionisanje i razlikuju se samo po tome kako su redovi jednog bucketa smješteni u memoriji. Radix lanac pool je radix lanac kojem se mijenja samo memorija za particije. Radix lanac opt i radix lanac unroll su radix lanac pool sa dvije različite optimizacije particionisanja, nastale na osnovu VTune analize. Paralelne verzije (OpenMP) su paralelizacije radix lanac unroll (v7) i radix lanac pool (v5). Zovu se po verziji od koje polaze: **v7-omp**, **v7-omp-simd**, **v5-omp** i **v5-omp-simd**. Programi, CSV-ovi i VTune sažeci zadržavaju brojeve 8–11.

**Sekvencijalne verzije**

| Verzija | Šta radi | Hash tabela (raspored bucketa) |
|---|---|---|
| **naivni** | jedna hash tabela za cijelu R (build), pa probe svakim redom S | lista čvorova alociranih sa `new` ([`cvor_tabela.hpp`](cvor_tabela.hpp)) |
| **radix čvorovi** | R i S se podijele na 2^B particija po donjih B bitova ključa, pa hash join po particijama | ista tabela od čvorova, nova za svaku particiju |
| **radix lanac** | isto particionisanje | lanac kroz nizove indeksa ([`lanac_tabela.hpp`](lanac_tabela.hpp)), jedna tabela za sve particije |
| **radix CSR** | isto particionisanje | uzastopan komad jednog niza, bez lanca ([`csr_tabela.hpp`](csr_tabela.hpp)), jedna tabela za sve particije |
| **radix lanac pool** | isto particionisanje, ali u bafere zauzete jednom, unaprijed (kao memorijski pool u bazi) | ista kao radix lanac |
| **radix lanac opt** | kao radix lanac pool, ali particionisanje piše preko write-combining bafera od jedne keš linije, plus `__restrict` ([`radix_opt.hpp`](radix_opt.hpp)) | lanac kroz nizove indeksa, nizovi zauzeti jednom za najveću particiju |
| **radix lanac unroll** | kao radix lanac pool, ali particionisanje sa unrollingom po 4 reda: 4 odvojena histograma i raspodjela 4 reda po iteraciji (`particionisi_u4` u [`radix_join.hpp`](radix_join.hpp)) | ista kao radix lanac |

**Paralelne verzije (OpenMP, [`radix_omp.hpp`](radix_omp.hpp))**

| Verzija | Program | Šta radi | Hash tabela (raspored bucketa) |
|---|---|---|---|
| **v7-omp** | `v8_radix_lanac_omp` | kao radix lanac unroll, ali obje faze u više niti: svaka nit particioniše svoj komad sa svojim histogramom, a particije se dijele nitima dinamički | ista kao radix lanac, jedna po niti |
| **v7-omp-simd** | `v9_radix_lanac_omp_simd` | kao v7-omp, ali particije i hash bloka od 256 redova računa SIMD petlja (`#pragma omp simd`) | ista kao radix lanac (`LanacTabelaSimd`, isti hash), jedna po niti |
| **v5-omp** | `v10_radix_lanac_pool_omp` | kao v7-omp, ali particionisanje bez unrollinga, kao radix lanac pool | ista kao radix lanac, jedna po niti |
| **v5-omp-simd** | `v11_radix_lanac_pool_omp_simd` | kao v7-omp-simd, ali particionisanje bez unrollinga | ista kao v7-omp-simd |

Tabela od čvorova je namjerno spora referentna verzija: na vrhu [`cvor_tabela.hpp`](cvor_tabela.hpp) su numerisane njene slabosti [1]–[6]. Radix lanac uklanja [1], [2], [3] i [6], a radix CSR uklanja i [5] (obilazak lanca). [4] ostaje u svim verzijama.

Na našim podacima (gusti ključevi, savršeni lanci od jednog reda) radix CSR ima ~15–20% brži probe, ali 4–5× skuplji build (redovi se premještaju po bucketima), pa ukupno nije brži od radix lanac.

Radix lanac pool ne traži novu memoriju od operativnog sistema u svakom pokretanju, pa ne plaća page faultove, i particionisanje je ~2× brže. To je ista implementacija algoritma kao radix lanac, samo sa memorijom zauzetom izvan mjerenja. Ubrzanje je stvarno kad isti proces izvršava mnogo joinova i ponovo koristi memoriju (kao baza sa memorijskim poolom). Za jedan, izolovan join pool verzija traje isto kao radix lanac. Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#5-radix-lanac-pool-memorija-za-particije-zauzeta-unaprijed).

Radix lanac opt smanjuje Store Bound (DTLB) iz VTune analize radix lanac poola sa ~20% na ~6%, ali dodaje pogrešno predviđene skokove, pa je sa B = 8 oko 5% sporija. Brža je tek od B ≈ 11. Postoji samo kao VTune program, nije u `main.cpp`. Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#6-radix-lanac-opt-write-combining-baferi).

Radix lanac unroll daje procesoru više nezavisnog posla po iteraciji particionisanja. VTune za radix lanac pool pokazuje da particionisanje uzima ~70% vremena, uz Back-End Bound 66% i Memory Bound 44%. Izlaz je identičan kao kod radix lanac poola (provjerava [`test_unroll.cpp`](test_unroll.cpp)). Na i7-11800H je particionisanje 3–6% brže pri B = 6–8, a 14–18% sporije pri B = 4. Ukupno je 2–4% brža od radix lanac poola i najbrža je jednonitna verzija sa oba kompajlera (B = 8: GCC 46,4 prema 47,3 ms, MSVC 47,4 prema 48,9 ms). Razlika je potvrđena u 30 naizmjeničnih krugova, gdje je bila brža u 24–26 od 30. Postoji samo kao VTune program. Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#7-radix-lanac-unroll-particionisanje-sa-unrollingom-po-4-reda).

v7-omp (8–16 niti) je ~3–3,5× brža od radix lanac unroll (16 niti: GCC 14,4 ms, MSVC 14,1 ms). Join po particijama skalira ~6× sa 16 niti, ali particionisanje prestaje skalirati već na 4 niti (~2,7×), jer potroši propusnost RAM-a; zato hyperthreading (8 → 16 niti) ukupno ne pomaže. Izlaz particionisanja je bajt po bajt isti kao kod jednonitne verzije (provjerava [`test_omp.cpp`](test_omp.cpp)). Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#8-radix-lanac-openmp-verzija-7-u-više-niti).

v7-omp-simd vektorizuje računanje particija i hasha (oba kompajlera to potvrđuju), ali nije brža: sa jednom niti je 2–25% sporija od v7-omp, a sa 8–16 niti jednaka. Vrijeme odlazi na nasumične upise i obilazak lanaca, ne na računanje. Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#9-radix-lanac-openmp--simd-verzija-8-sa-vektorizovanim-hashom).

v5-omp i v5-omp-simd provjeravaju da li se prednost unrollinga zadržava u više niti. Ne zadržava se: sa 16 niti su sve četiri paralelne verzije unutar 1 ms (13,5–14,4 ms), a u 30 naizmjeničnih krugova v5-omp i v7-omp imaju istu medijanu (GCC 14,0 ms, MSVC 13,6 ms), bez dosljednog pobjednika. Sa jednom niti particionisanje ograničava latencija, pa unrolling pomaže, a sa više niti ga ograničava propusnost memorije, koju unrolling ne mijenja. Detaljnije u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#10-i-11-radix-lanac-pool-openmp-v5-omp-i-v5-omp-simd).

## Fajlovi

| Fajl | Sadržaj |
|---|---|
| [`main.cpp`](main.cpp) | mjeri verzije 1–5 (radix za B = 2, 4, 6, 8) i ispisuje tabelu |
| [`hash_join.hpp`](hash_join.hpp) | naivni hash join: build (hash tabela od cijele R) + probe (svaki red S) |
| [`radix_join.hpp`](radix_join.hpp) | particionisanje R i S (u novu ili postojeću memoriju; `particionisi_u4` sa unrollingom za verziju 7), i join po particijama za čvorove, lanac i CSR |
| [`cvor_tabela.hpp`](cvor_tabela.hpp) | `CvorTabela`: lančana hash tabela sa čvorovima, sa spiskom namjernih slabosti za optimizaciju |
| [`lanac_tabela.hpp`](lanac_tabela.hpp) | `LanacTabela`: bucket je lanac kroz nizove indeksa, bez čvorova i bez alokacije po particiji |
| [`csr_tabela.hpp`](csr_tabela.hpp) | `CsrTabela`: bucket je uzastopan komad niza (histogram → prefiksni zbir → raspodjela) |
| [`common.hpp`](common.hpp) | generisanje podataka, provjera rezultata, mjerenje vremena i cache promašaja |
| [`duckdb_join.py`](duckdb_join.py) | isti join u DuckDB-u, za poređenje |
| [`radix_opt.hpp`](radix_opt.hpp) | verzija 6: particionisanje preko write-combining bafera i join sa nizovima zauzetim jednom |
| [`radix_omp.hpp`](radix_omp.hpp) | paralelne verzije 8–11: particionisanje (sa unrollingom i bez njega) i join po particijama u više niti (OpenMP), i SIMD računanje particija i hasha |
| [`vtune_main.cpp`](vtune_main.cpp) | jedna verzija joina po programu (`VARIJANTA` 1–11), za VTune |
| [`test_unroll.cpp`](test_unroll.cpp) | test: `particionisi_u4` (verzija 7) daje bajt po bajt isti izlaz kao `particionisi_u` (verzija 5) |
| [`test_omp.cpp`](test_omp.cpp) | test za verzije 8–11 (iste particije i isti rezultat za 1–16 niti); sa argumentom `faze` mjeri particionisanje i join posebno |
| [`analiza_omp.cpp`](analiza_omp.cpp) | mjerenja za analizu paralelizacije v5-omp: faze za 1–16 niti, propusnost RAM-a, takt, cijena regija i barriera, zamke iz vježbe kao namjerno lošije varijante i poređenje rasporeda (`schedule`); podaci u `docs/analiza_omp/` |
| [`ANALIZA_OMP.md`](ANALIZA_OMP.md) / [`RASPORED_OMP.md`](RASPORED_OMP.md) | zašto v5-omp sa 16 niti daje samo ~3,2–3,4× (Amdahl, gornje granice, zamke), i izbor rasporeda iteracija |
| [`build.bat`](build.bat) / [`build_gcc.sh`](build_gcc.sh) | prevode `vtune_main.cpp` u 11 programa, MSVC-om (`bin\`) ili GCC-om (`bin\gcc\`); OpenMP samo za v8–v11 |
| [`vtune_sve.ps1`](vtune_sve.ps1) | pokreće VTune analizu za svih 11 programa i snima sažetke u `docs\` |
| [`docs/vtune_poredjenje.html`](docs/vtune_poredjenje.html) | vizuelno poređenje vremena i VTune rezultata svih 11 verzija, GCC i MSVC (sekvencijalne i paralelne u odvojenim grafovima) |
| [`vizualizacija.html`](vizualizacija.html) | vizualizacija rasporeda tabele od čvorova i lanca |

## Pokretanje

```
./join [N_R] [N_S]      # podrazumijevano N_R = 1 000 000, N_S = 10 000 000
```

Cache promašaji se mjere samo na **Linuxu** (i WSL-u). Na Windowsu i macOS-u se mjeri samo vrijeme, a u kolonama `L1D/red` i `LLC/red` piše `-`.

### Linux

```bash
sudo apt install -y g++            # Ubuntu/Debian; na drugim distribucijama paket g++ / gcc-c++
g++ -O2 -std=c++17 main.cpp -o join
./join
```

Ako u kolonama za cache promašaje piše `-`, brojače blokira `/proc/sys/kernel/perf_event_paranoid` (treba biti ≤ 2):

```bash
sudo sysctl kernel.perf_event_paranoid=2
```

### Windows

**Preko WSL-a (preporučeno, mjeri i cache promašaje).** Iz PowerShella:

```powershell
cd C:\dev\radix-hash-join
wsl
```

pa u WSL-u isto kao za Linux:

```bash
sudo apt install -y g++
g++ -O2 -std=c++17 main.cpp -o join
./join
```

**Bez WSL-a (samo vrijeme).** U „x64 Native Tools Command Prompt for VS“ (Visual Studio sa C++ podrškom):

```bat
cl /O2 /std:c++17 /EHsc main.cpp /Fe:join.exe
join.exe
```

### macOS (samo vrijeme)

```bash
xcode-select --install             # jednom, instalira clang
clang++ -O2 -std=c++17 main.cpp -o join
./join
```

## Poređenje sa DuckDB-om

`duckdb_join.py` izvršava isti join u [DuckDB](https://duckdb.org)-u kao industrijsku referencu: podaci iste raspodjele, ista provjera rezultata, 1 zagrijavanje + 10 mjerenja, i podrazumijevano **1 nit** (fer poređenje sa sekvencijalnim verzijama).

Skript mjeri dva upita: **join upit** i **isti upit bez joina** (samo skeniranje R i S i agregacija). Njihova razlika, **procjena samog joina**, je ono što je najbliže koloni `ukupno` iz `./join`. Za fer poređenje pokreni oba programa jedan za drugim, sa istim veličinama, npr. `./join 4000000 16000000 && python duckdb_join.py 4000000 16000000`.

```
python duckdb_join.py [N_R] [N_S] [niti]   # podrazumijevano 1 000 000, 10 000 000, 1
```

Potreban je Python 3 i paket `duckdb`.

**Linux / WSL, macOS:**

```bash
python3 -m venv .venv              # na Ubuntu/WSL prvo: sudo apt install -y python3-venv
. .venv/bin/activate
pip install duckdb
python duckdb_join.py
```

**Windows (PowerShell).** Ako Python nije instaliran (`py` nije prepoznat), instaliraj ga pa ponovo otvori PowerShell. Jednostavnije je pokrenuti skript u WSL-u, kao za Linux.

```powershell
winget install -e --id Python.Python.3.13      # samo ako Python nije instaliran
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned   # samo ako Activate.ps1 javi gresku
py -m venv .venv
.venv\Scripts\Activate.ps1
pip install duckdb
python duckdb_join.py
```

## Profiliranje u Intel VTune-u (Windows)

Svaka verzija joina se prevodi u svoj `.exe`, koji pokreće samo tu verziju:

```bat
build.bat
```

Nastaju `bin\v1_naivni.exe`, `bin\v2_radix_cvorovi.exe`, `bin\v3_radix_lanac.exe`, `bin\v4_radix_csr.exe`, `bin\v5_radix_lanac_pool.exe`, `bin\v6_radix_lanac_opt.exe`, `bin\v7_radix_lanac_unroll.exe`, `bin\v8_radix_lanac_omp.exe`, `bin\v9_radix_lanac_omp_simd.exe`, `bin\v10_radix_lanac_pool_omp.exe` i `bin\v11_radix_lanac_pool_omp_simd.exe`.
Verzija 6 (`radix_opt.hpp`) je radix lanac pool sa software write-combining baferima pri particionisanju i `__restrict`. Sa B = 8 smanjuje Store Bound (DTLB), ali dodaje pogrešno predviđene skokove, pa je oko 5% sporija od verzije 5. Brža je tek od B ≈ 11.
Verzija 7 je radix lanac pool sa unrollingom particionisanja po 4 reda. Na ovom računaru je 2–4% brža od verzije 5, sa oba kompajlera (vidi gore).
Test ispravnosti za verziju 7: `g++ -O2 -std=c++17 test_unroll.cpp -o bin/gcc/test_unroll.exe && bin/gcc/test_unroll.exe`.
Verzije 8–11 (v7-omp, v7-omp-simd, v5-omp, v5-omp-simd) su višenitne (OpenMP); broj niti se bira sa `OMP_NUM_THREADS` (npr. `set OMP_NUM_THREADS=8`), a podrazumijevano su sve logičke jezgre. Prevode se sa `/openmp` (v8, v10) i `/openmp:experimental /DRJ_OMP_SIMD` (v9, v11), odnosno `-fopenmp`; ostale verzije bez OpenMP-a.
Test za verzije 8–11: `g++ -O2 -std=c++17 -fopenmp -static test_omp.cpp -o bin/gcc/test_omp.exe && bin/gcc/test_omp.exe` (sa argumentom `faze` mjeri particionisanje i join posebno).
Analiza paralelizacije: `g++ -O2 -std=c++17 -fopenmp -static analiza_omp.cpp -o bin/gcc/analiza_omp.exe`, pa `bin/gcc/analiza_omp.exe test` i modovi `faze`, `propusnost`, `takt`, `region`, `zamke`, `raspored` i `raspored_part` (vidi [ANALIZA_OMP.md](ANALIZA_OMP.md)). MSVC: `cl /O2 /EHsc /std:c++17 /openmp analiza_omp.cpp`.
Treba Visual Studio 2022 ili Build Tools 2022 sa "Desktop development with C++" (dovoljni su MSVC v143 i Windows 11 SDK). Ako je instaliran VTune, koristi se ITT API, pa VTune mjeri samo join, bez generisanja podataka.

Iste verzije se mogu prevesti i GCC-om (MSYS2 UCRT64, `pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libgomp`; libgomp treba za v8–v11 zbog statičkog linkovanja):

```bash
./build_gcc.sh
```

Programi idu u `bin/gcc/`, pa se mogu porediti sa MSVC verzijama iz `bin/`. ITT API se prevodi iz VTune SDK izvora (`sdk/src/ittnotify`).
GCC pravi DWARF simbole, a ne PDB, pa VTune možda neće pokazati imena funkcija.

Argumenti: `v1_naivni.exe [N_R] [N_S] [B] [sekunde]`. Podrazumijevane vrijednosti su 1M, 10M, B = 8 i 3 s.
Join se ponavlja dok ne prođe zadato vrijeme, jer VTune treba bar oko 1 s za pouzdane metrike (MUX reliability > 0.8).

Za hardverske brojače (Microarchitecture Exploration) hipervizor mora biti isključen:
`bcdedit /set hypervisorlaunchtype off`, pa restart. WSL tada ne radi. Vraća se sa `auto`.

`vtune_sve.ps1` profilira svih 11 verzija i snima sažetke u `docs/gcc/` (ili `docs/msvc/` sa `-Kompajler msvc`). Pokreće se iz PowerShella otvorenog kao administrator:

```powershell
cd C:\dev\radix-hash-join
powershell -ExecutionPolicy Bypass -File .\vtune_sve.ps1                  # GCC programi iz bin\gcc\
powershell -ExecutionPolicy Bypass -File .\vtune_sve.ps1 -Kompajler msvc  # MSVC programi iz bin\
```

Puni rezultati za VTune GUI (File → Open → Result) su u `vtune_rezultati\<kompajler>\<verzija>\`. Screenshotovi sažetaka su u `docs/v1.png` … `docs/v6.png`, a tabela i zaključci u [DOKUMENTACIJA.md](DOKUMENTACIJA.md#profiliranje-u-vtune-u).

Profiliranje treba raditi na struji (na bateriji procesor radi na ~1,5 GHz, pa su rezultati neuporedivi), a VTune GUI mora biti zatvoren dok se rezultati čitaju iz komandne linije (inače je baza zaključana).

Vizuelno poređenje GCC i MSVC rezultata je u [`docs/vtune_poredjenje.html`](docs/vtune_poredjenje.html) (otvara se dvoklikom, bez interneta; prekidač GCC / MSVC). Podaci su ugrađeni iz:
- `docs/gcc/vtune_gcc_tigerlake.csv` i `docs/msvc/vtune_msvc_tigerlake.csv`: VTune metrike iz sažetaka
- `docs/vtune_ponavljanja.csv`: broj joinova u svakom VTune pokretanju
- `docs/vrijeme_svih_tigerlake.csv`: vrijeme po joinu, mjereno bez VTune-a, svih 22 programa (11 verzija, oba kompajlera) u istoj sesiji
