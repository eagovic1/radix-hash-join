#!/bin/bash
# v5 i v5-omp-simd (v11) na vecim podacima, GCC i MSVC, 3 naizmjenicna kruga.
# Pokretanje iz korijena repoa: bash docs/analiza_omp/veliki_skupovi.sh (~14 min)
out=docs/analiza_omp/veliki_skupovi.csv
echo "krug,kompajler,verzija,N_R,N_S,B,ponavljanja,ukupno_s,ms" > $out
for krug in 1 2 3; do
  for vel in "1000000 10000000" "4000000 40000000" "10000000 100000000" "25000000 250000000"; do
    set -- $vel; NR=$1; NS=$2
    Bs="8 10 12"; [ $NR = 25000000 ] && Bs="8 10 12 13"
    for B in $Bs; do
      for k in gcc msvc; do
        d=bin; [ $k = gcc ] && d=bin/gcc
        for v in v5_radix_lanac_pool v11_radix_lanac_pool_omp_simd; do
          l=$($d/$v.exe $NR $NS $B 2 | grep '^OK')
          p=$(echo "$l" | sed -E 's/OK: ([0-9]+) ponavljanja, ukupno ([0-9.]+) s, prosjek ([0-9.]+) ms.*/\1,\2,\3/')
          echo "$krug,$k,$v,$NR,$NS,$B,$p" >> $out
        done
      done
    done
    echo "krug $krug, R=$NR gotovo $(date +%H:%M:%S)"
  done
done
echo GOTOVO
