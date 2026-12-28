#!/bin/bash
# Compila los seis modulos (un warning es un error) y corre las pruebas de punta a punta.
# Uso: tests/run_tests.sh [filtro ...]      Ej: tests/run_tests.sh mutex compactacion
set -e
cd "$(dirname "$0")/.."

for modulo in kernel_memory kernel_scheduler cpu memory_stick swap io; do
    make -s -C "$modulo" CDEBUG="-g -Wall -Wextra -Werror -DDEBUG"
done
python3 tests/pruebas.py "$@"
