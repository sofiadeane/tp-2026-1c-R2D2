# R2D2: simulador de un sistema operativo distribuido

[![Pruebas](https://github.com/sofiadeane/tp-2026-1c-R2D2/actions/workflows/pruebas.yml/badge.svg)](https://github.com/sofiadeane/tp-2026-1c-R2D2/actions/workflows/pruebas.yml)

Trabajo práctico grupal de Sistemas Operativos (UTN FRBA, primer cuatrimestre de 2026),
en C. Seis programas independientes se comunican por TCP y simulan un sistema operativo:
planificación de procesos, memoria segmentada, intercambio a disco y entrada/salida.

El repositorio original del grupo se borró. Este se publicó a partir de una copia local, con
la historia completa y el acuerdo del equipo. Después de la entrega se auditó y se
corrigieron errores: [AUDITORIA.md](AUDITORIA.md) cuenta qué se encontró, qué se arregló y
qué quedó pendiente.

## Módulos

| Módulo | Qué hace |
|---|---|
| `kernel_scheduler` | Planifica: FIFO, Round Robin o colas multinivel (CMN) con desalojo. Mutex con herencia de prioridades, suspensión de procesos y syscalls |
| `kernel_memory` | Administra la memoria: segmentos, Best/Worst Fit, compactación e intercambio a SWAP. También entrega las instrucciones y guarda los contextos |
| `cpu` | Ciclo de instrucción, traducción de direcciones e interrupciones |
| `memory_stick` | Un banco de memoria física. Se pueden conectar varios, incluso con el sistema andando |
| `swap` | Guarda en un archivo los segmentos de los procesos suspendidos |
| `io` | Un dispositivo: `SLEEP`, `STDIN` o `STDOUT` |
| `utils` | Biblioteca común: conexiones y paquetes |

```mermaid
flowchart LR
    io[io] <--> ks[kernel_scheduler]
    cpu[cpu] <--> ks
    ks <--> km[kernel_memory]
    cpu <--> km
    cpu <--> ms[memory_stick]
    km <--> ms
    km <--> swap[swap]
```

## Compilar y probar

Solo compila en Linux. Con Docker anda en cualquier sistema:

```bash
git clone --recurse-submodules https://github.com/sofiadeane/tp-2026-1c-R2D2
cd tp-2026-1c-R2D2
docker build -t r2d2 .
docker run --rm --init -v "$PWD":/tp r2d2 tests/run_tests.sh
```

`tests/run_tests.sh` compila los seis módulos y corre [tests/pruebas.py](tests/pruebas.py):
31 pruebas que levantan el sistema completo, le hacen ejecutar scripts y miran cómo termina
cada proceso. Las que empiezan con `red_` se conectan como un cliente hostil y mandan datos
inválidos. GitHub Actions corre lo mismo en cada push.

Sin Docker hace falta instalar la [so-commons-library] y correr `make` en cada módulo.

## Usarlo a mano

Cada módulo va en su terminal, dentro de su carpeta y en este orden:

```bash
cd kernel_memory    && ./bin/kernel_memory kernel_memory.config
cd swap             && ./bin/swap swap.config
cd memory_stick     && ./bin/memory_stick memory_stick.config 256
cd kernel_scheduler && ./bin/kernel_scheduler scheduler.config PLANI_PRE_0.prc
cd io               && ./bin/io io.config SLEEP
cd cpu              && ./bin/cpu cpu.config 0
```

El último argumento de `kernel_scheduler` es el script del proceso inicial. Se busca en
`SCRIPTS_BASEPATH` (`kernel_memory.config`), que apunta a [las pruebas de la cátedra][pruebas].

[so-commons-library]: https://github.com/sisoputnfrba/so-commons-library
[pruebas]: https://github.com/sisoputnfrba/plug-n-pray-pruebas
