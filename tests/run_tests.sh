#!/bin/bash
# ============================================================
# TP SO R2D2 — Módulo de Testeo
# ============================================================
# Cómo correr:
#   cd /home/utnso/Documents/tp-2026-1c-R2D2
#   chmod +x tests/run_tests.sh
#   ./tests/run_tests.sh
#
# Los logs de cada módulo quedan en /tmp/:
#   test_km.log, test_ks.log, test_cpu.log, test_ms.log, test_io.log
# ============================================================

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PRUEBAS="$ROOT/plug-n-pray-pruebas-main"

# ── Colores ──────────────────────────────────────────────────
VERDE='\033[0;32m'
ROJO='\033[0;31m'
AMARILLO='\033[1;33m'
AZUL='\033[0;34m'
RESET='\033[0m'

TESTS_OK=0
TESTS_FAIL=0
TESTS_SKIP=0

# PIDs de procesos iniciados en el test actual
PIDS=()

# ── Salida del script: matar todo lo que quedó corriendo ─────
trap 'limpiar; exit' INT TERM EXIT


# ── Funciones de utilidad ────────────────────────────────────

ok()   { echo -e "  ${VERDE}[OK]${RESET}   $1"; TESTS_OK=$((TESTS_OK+1)); }
fail() { echo -e "  ${ROJO}[FAIL]${RESET} $1"; TESTS_FAIL=$((TESTS_FAIL+1)); }
skip() { echo -e "  ${AMARILLO}[SKIP]${RESET} $1"; TESTS_SKIP=$((TESTS_SKIP+1)); }
info() { echo -e "  ${AZUL}[INFO]${RESET} $1"; }
titulo() { echo -e "\n${AZUL}═══ $1 ═══${RESET}"; }

# Mata todos los procesos del test actual y libera los puertos
limpiar() {
    for pid in "${PIDS[@]}"; do
        kill "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
    done
    PIDS=()
    sleep 0.8  # dar tiempo para que los puertos se liberen
}

# Espera hasta que el puerto esté abierto (max $2 * 0.5s = $2/2 segundos)
esperar_puerto() {
    local puerto=$1
    local intentos=$2
    local i=0
    while [ "$i" -lt "$intentos" ]; do
        nc -z 127.0.0.1 "$puerto" 2>/dev/null && return 0
        sleep 0.5
        i=$((i+1))
    done
    return 1
}

# Compila un módulo con make y reporta OK/FAIL
compilar() {
    local nombre=$1
    local dir="$ROOT/$nombre"
    if make -C "$dir" -s 2>/dev/null; then
        ok "Compilación de $nombre"
    else
        fail "Compilación de $nombre — revisar errores con: make -C $nombre"
    fi
}

# Inicia Kernel Memory en background (debe ejecutarse desde su propio directorio)
iniciar_km() {
    (cd "$ROOT/kernel_memory" && exec ./bin/kernel_memory) > /tmp/test_km.log 2>&1 &
    PIDS+=($!)
}

# Inicia Memory Stick en background (debe ejecutarse desde su propio directorio)
iniciar_ms() {
    (cd "$ROOT/memory_stick" && exec ./bin/memory_stick) > /tmp/test_ms.log 2>&1 &
    PIDS+=($!)
}

# Inicia Kernel Scheduler con el .prc indicado
iniciar_ks() {
    local prc=$1
    (cd "$ROOT/kernel_scheduler" && exec ./bin/kernel_scheduler src/scheduler.config "$prc") > /tmp/test_ks.log 2>&1 &
    PIDS+=($!)
}

# Inicia CPU con el cpu_id indicado
iniciar_cpu() {
    local cpu_id=${1:-1}
    (cd "$ROOT/cpu" && exec ./bin/cpu cpu.config "$cpu_id") > /tmp/test_cpu.log 2>&1 &
    PIDS+=($!)
}

# Inicia IO con el nombre indicado (ej: "STDIN_STDOUT")
iniciar_io() {
    local nombre=${1:-"STDIN_STDOUT"}
    (cd "$ROOT/io" && exec ./bin/io io.config "$nombre") > /tmp/test_io.log 2>&1 &
    PIDS+=($!)
}


# ── Tests de diagnóstico — siempre corren ────────────────────

test_configs() {
    titulo "Diagnóstico — archivos de configuración"

    # SCRIPTS_BASEPATH en KM debe apuntar a la carpeta de pruebas
    local basepath
    basepath=$(grep "SCRIPTS_BASEPATH" "$ROOT/kernel_memory/kernel_memory.config" | cut -d= -f2 | tr -d ' ')
    if [ -d "$basepath" ]; then
        ok "SCRIPTS_BASEPATH existe: $basepath"
    else
        fail "SCRIPTS_BASEPATH apunta a carpeta inexistente: '$basepath'"
        info "    → Debería ser: $PRUEBAS"
        info "    → Corrección: editar kernel_memory/kernel_memory.config"
    fi

    # IP del Memory Stick debe ser localhost para correr en la misma máquina
    local ip_ms
    ip_ms=$(grep "^IP=" "$ROOT/memory_stick/memory_stick.config" | cut -d= -f2 | tr -d ' ')
    if [ "$ip_ms" = "127.0.0.1" ]; then
        ok "Memory Stick usa IP localhost (127.0.0.1)"
    else
        fail "Memory Stick tiene IP='$ip_ms' — debería ser 127.0.0.1 para pruebas locales"
        info "    → Corrección: editar memory_stick/memory_stick.config, cambiar IP=127.0.0.1"
    fi

    # SEGMENT_MAX_SIZE en KM y CPU deben coincidir para las pruebas de memoria
    local seg_km seg_cpu
    seg_km=$(grep "SEGMENT_MAX_SIZE" "$ROOT/kernel_memory/kernel_memory.config" | cut -d= -f2 | tr -d ' ')
    seg_cpu=$(grep "SEGMENT_MAX_SIZE" "$ROOT/cpu/cpu.config" | cut -d= -f2 | tr -d ' ')
    if [ "$seg_km" = "$seg_cpu" ]; then
        ok "SEGMENT_MAX_SIZE coincide en KM y CPU: $seg_km"
    else
        fail "SEGMENT_MAX_SIZE NO coincide: KM=$seg_km vs CPU=$seg_cpu — las pruebas de memoria darán SEG_FAULT"
        info "    → Para pruebas de memoria (RESULTADOS.md): ambos deben ser 128"
    fi

    # Verificar que los .prc de las pruebas oficiales existan
    for prc in PLANI_PRE_0 PLANI_PRE_1 PLANI_PRE_2 PLANI_PRE_3 \
               MEMORIA_PRE_0 MEMORIA_PRE_1 MEMORIA_PRE_2 MEMORIA_PRE_3; do
        if [ -f "$PRUEBAS/$prc.prc" ]; then
            ok "Archivo oficial existe: $prc.prc"
        else
            fail "Falta archivo oficial: $PRUEBAS/$prc.prc"
        fi
    done
}

test_compilacion() {
    titulo "Diagnóstico — compilación de módulos"
    compilar "utils"
    compilar "kernel_memory"
    compilar "kernel_scheduler"
    compilar "cpu"
    compilar "memory_stick"
    compilar "io"
}


# ── Tests de conectividad — funcionan en el estado actual ────

test_km_inicia() {
    titulo "Conectividad — Kernel Memory levanta en puerto 8000"

    iniciar_km

    if esperar_puerto 8000 12; then
        ok "Kernel Memory escucha en puerto 8000"
    else
        fail "Kernel Memory no levantó en 6 segundos (ver /tmp/test_km.log)"
    fi

    limpiar
}

test_ms_conecta_km() {
    titulo "Conectividad — Memory Stick se conecta a Kernel Memory"

    local ip_ms
    ip_ms=$(grep "^IP=" "$ROOT/memory_stick/memory_stick.config" | cut -d= -f2 | tr -d ' ')
    if [ "$ip_ms" != "127.0.0.1" ]; then
        skip "Memory Stick IP no es localhost — corregir memory_stick.config primero"
        return
    fi

    iniciar_km
    if ! esperar_puerto 8000 12; then
        fail "KM no levantó, no se puede probar la conexión del Memory Stick"
        limpiar; return
    fi

    iniciar_ms
    sleep 2

    if grep -q "Memory Stick" /tmp/test_km.log 2>/dev/null; then
        ok "Memory Stick se registró en Kernel Memory"
    else
        fail "Memory Stick no apareció en el log de KM (ver /tmp/test_km.log y /tmp/test_ms.log)"
    fi

    limpiar
}

test_ks_conecta_km() {
    titulo "Conectividad — Kernel Scheduler se conecta a Kernel Memory"

    iniciar_km
    if ! esperar_puerto 8000 12; then
        fail "KM no levantó"
        limpiar; return
    fi

    # Usamos PLANI_PRE_2 como proceso inicial (el más simple, sin IO)
    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto 7000 12; then
        fail "Kernel Scheduler no levantó en 6 segundos (ver /tmp/test_ks.log)"
        limpiar; return
    fi

    sleep 1
    if grep -q "Kernel Scheduler" /tmp/test_km.log 2>/dev/null; then
        ok "Kernel Scheduler conectado a Kernel Memory"
    else
        fail "KS no apareció en el log de KM (ver /tmp/test_km.log y /tmp/test_ks.log)"
    fi

    limpiar
}

test_cpu_conecta() {
    titulo "Conectividad — CPU se conecta a KS y KM"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    sleep 2

    local hs_ks hs_km
    hs_ks=$(grep -c "Handshake exitoso con kernel scheduler" /tmp/test_cpu.log 2>/dev/null)
    hs_km=$(grep -c "Handshake exitoso con kernel memory"    /tmp/test_cpu.log 2>/dev/null)

    if [ "$hs_ks" -ge 1 ] && [ "$hs_km" -ge 1 ]; then
        ok "CPU completó handshake con Kernel Scheduler y Kernel Memory"
    elif [ "$hs_ks" -ge 1 ]; then
        fail "CPU conectó a KS pero falló con KM (ver /tmp/test_cpu.log)"
    elif [ "$hs_km" -ge 1 ]; then
        fail "CPU conectó a KM pero falló con KS (ver /tmp/test_cpu.log)"
    else
        fail "CPU no pudo conectarse (ver /tmp/test_cpu.log)"
    fi

    limpiar
}

test_io_conecta() {
    titulo "Conectividad — IO se conecta a Kernel Scheduler"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_io "STDIN_STDOUT"
    sleep 2

    if grep -q "Handshake exitoso con kernel scheduler" /tmp/test_io.log 2>/dev/null; then
        ok "IO conectado a Kernel Scheduler"
    else
        fail "IO no completó el handshake (ver /tmp/test_io.log)"
    fi

    limpiar
}

test_ms_servidor() {
    titulo "Conectividad — Memory Stick levanta su servidor para CPUs"

    local ip_ms puerto_ms
    ip_ms=$(grep "^IP=" "$ROOT/memory_stick/memory_stick.config" | cut -d= -f2 | tr -d ' ')
    if [ "$ip_ms" != "127.0.0.1" ]; then
        skip "Memory Stick IP no es localhost — saltear"
        return
    fi
    puerto_ms=$(grep "PUERTO_ESCUCHA" "$ROOT/memory_stick/memory_stick.config" | cut -d= -f2 | tr -d ' ')

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    if esperar_puerto "$puerto_ms" 10; then
        ok "Memory Stick escucha en puerto $puerto_ms (listo para CPUs)"
    else
        fail "Memory Stick no levantó su servidor en puerto $puerto_ms"
    fi

    limpiar
}


# ────────────────────────────────────────────────────────────────────────────────
# PRUEBAS OFICIALES — PLANIFICACIÓN
# ────────────────────────────────────────────────────────────────────────────────
#
# ESTADO: NO FUNCIONAN en la rama main actual.
#
# MOTIVO: kernel_memory/src/main.c no implementa las operaciones del Issue 3:
#
#   - PEDIR_INSTRUCCIONES (case vacío, cae al default: log_warning)
#     → CPU llama a fetch() → envía PEDIR_INSTRUCCIONES → KM no responde nada
#     → CPU queda colgada esperando recibir_buffer()
#
#   - PEDIR_CONTEXTO (case vacío)
#     → CPU llama a pedir_contexto() antes de ejecutar → también queda colgada
#
#   - GUARDAR_CONTEXTO (case vacío)
#
#   - INICIAR_PROCESO (solo loguea, no crea t_proceso_km ni almacena el path)
#     → KM no sabe de qué archivo leer instrucciones
#
# QUÉ IMPLEMENTAR para desbloquear estos tests (en kernel_memory/src/main.c):
#
#   case INICIAR_PROCESO:
#       - Recibir pid + path del archivo .prc
#       - Crear un t_proceso_km con esos datos
#       - Guardar el proceso en lista_procesos
#
#   case PEDIR_INSTRUCCIONES:
#       - Recibir pid + program_counter
#       - Abrir el archivo .prc del proceso (SCRIPTS_BASEPATH + "/" + path)
#       - Leer la línea número program_counter (base 0)
#       - Enviar de vuelta: op_code PEDIR_INSTRUCCIONES + buffer con la instrucción
#
#   case PEDIR_CONTEXTO:
#       - Recibir pid
#       - Buscar el proceso en lista_procesos
#       - Enviar: registros (t_registros_cpu) + tabla de segmentos del proceso
#
#   case GUARDAR_CONTEXTO:
#       - Recibir pid + t_registros_cpu
#       - Actualizar los registros del proceso en lista_procesos
#
# CÓMO HABILITAR: quitar el bloque : <<'...' ... '...' del test que quieran correr.
# ────────────────────────────────────────────────────────────────────────────────

# ── PRUEBA OFICIAL: PLANI_PRE_0 ──────────────────────────────
# Descripción: proceso orquestador que crea 5 sub-procesos usando INIT_PROC
#   - INIT_PROC PLANI_PRE_1.prc 3  (x2)
#   - INIT_PROC PLANI_PRE_2.prc 2  (x2)
#   - INIT_PROC PLANI_PRE_3.prc 1  (x1)
#   - EXIT
# Requiere: KM + KS + CPU + IO (los sub-procesos usan SLEEP)
# Tiempo esperado: ~40 segundos (los sub-procesos con SLEEP duermen 20s)
# Resultado esperado: los 5 sub-procesos terminan con FIN_PROCESO en el log de KS
test_plani_pre_0() {
    titulo "PLANI_PRE_0 — Orquestador (crea 5 procesos)"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_0.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 50

    local fin_count
    fin_count=$(grep -c "Fin de proceso" /tmp/test_ks.log 2>/dev/null || echo 0)
    if [ "$fin_count" -ge 5 ]; then
        ok "PLANI_PRE_0 — los 5 procesos terminaron ($fin_count FIN_PROCESO en log de KS)"
    else
        fail "PLANI_PRE_0 — solo $fin_count/5 procesos terminaron"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: PLANI_PRE_1 ──────────────────────────────
# Descripción: proceso con 2 bloques SET + SLEEP 20000ms
#   SET AX 1, SET BX 1, SLEEP 20000, SET AX 1, SET BX 1, SLEEP 20000, EXIT
# Requiere: KM + KS + CPU + IO (para SLEEP)
# Tiempo esperado: ~40 segundos
# Resultado esperado: FIN_PROCESO en log de KS, registros AX=1 BX=1 guardados en KM
test_plani_pre_1() {
    titulo "PLANI_PRE_1 — SETs + 2 SLEEPs de 20 segundos"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_1.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 50

    if grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "PLANI_PRE_1 — proceso terminó luego de 2 SLEEPs"
    else
        fail "PLANI_PRE_1 — proceso no terminó en el tiempo esperado"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: PLANI_PRE_2 ──────────────────────────────
# Descripción: CPU puro — bucle de 50 iteraciones con aritmética
#   SET AX 50, SET BX 1, SUB AX BX, JNZ AX 1, EXIT
# Requiere: KM + KS + CPU (sin IO, no tiene SLEEP)
# Tiempo esperado: ~5-10 segundos (50 instrucciones × INSTRUCTION_DELAY=500ms en KM)
# Resultado esperado: FIN_PROCESO en log de KS
# Nota: es la prueba más simple — primera en habilitar cuando Issue 3 esté implementado
test_plani_pre_2() {
    titulo "PLANI_PRE_2 — Bucle CPU puro (50 iteraciones)"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    sleep 30

    if grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "PLANI_PRE_2 — 50 iteraciones completadas, proceso terminó"
    else
        fail "PLANI_PRE_2 — proceso no terminó (KM respondió instrucciones: $(grep -c 'FETCH' /tmp/test_cpu.log 2>/dev/null || echo 0) fetches)"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: PLANI_PRE_3 ──────────────────────────────
# Descripción: sets de todos los registros (AX,BX,CX,DX,EAX,EBX,ECX,EDX,SI,DI)
#              intercalados con SLEEP 100ms, repetidos 4 veces. EXIT.
# Requiere: KM + KS + CPU + IO (para SLEEP)
# Tiempo esperado: ~5 segundos (4 × SLEEP 100ms)
# Resultado esperado: FIN_PROCESO, todos los registros guardados correctamente en KM
test_plani_pre_3() {
    titulo "PLANI_PRE_3 — Todos los registros + SLEEP breve (4 repeticiones)"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_3.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 20

    if grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "PLANI_PRE_3 — proceso terminó y todos los registros fueron procesados"
    else
        fail "PLANI_PRE_3 — proceso no terminó"
    fi

    limpiar
}


# ────────────────────────────────────────────────────────────────────────────────
# PRUEBAS OFICIALES — MEMORIA
# ────────────────────────────────────────────────────────────────────────────────
#
# ESTADO: NO FUNCIONAN en la rama main actual.
#
# MOTIVO principal: mismo que planificación (Issue 3, KM no sirve instrucciones).
#
# PROBLEMAS ADICIONALES específicos de memoria:
#
# 1. SCRIPTS_BASEPATH incorrecto en kernel_memory/src/kernel_memory.config:
#      Actual:   /home/utnso/plug-n-pray-pruebas
#      Correcto: /home/utnso/Documents/tp-2026-1c-R2D2/plug-n-pray-pruebas-main
#    → Sin esto, KM no puede abrir los archivos .prc de los procesos.
#
# 2. SEGMENT_MAX_SIZE debe ser 128 en AMBOS archivos (según RESULTADOS.md):
#      kernel_memory/src/kernel_memory.config: SEGMENT_MAX_SIZE=128
#      cpu/cpu.config:                          SEGMENT_MAX_SIZE=128
#    → Si no coinciden, traducir_direccion() en CPU calcula segmentos incorrectos.
#
# 3. MEM_ALLOC y MEM_FREE llegan a KS como SYSCALL pero KS no los maneja todavía.
#    manejar_op_cpu() solo tiene casos para MUTEX_LOCK y MUTEX_UNLOCK.
#    → KS debe agregar los casos "MEM_ALLOC" y "MEM_FREE" para reenviarlos a KM
#      y luego devolver respuesta a CPU.
#
# 4. Memory Stick: cambiar IP=127.0.0.1 en memory_stick/memory_stick.config.
#
# MEMORIA_PRE_3 tiene además un SEG_FAULT conocido — se documenta en detalle abajo.
# ────────────────────────────────────────────────────────────────────────────────

# ── PRUEBA OFICIAL: MEMORIA_PRE_0 ────────────────────────────
# Descripción: orquestador de memoria
#   INIT_PROC MEMORIA_PRE_3.prc 1, SLEEP 10000, INIT_PROC MEMORIA_PRE_1.prc 2,
#   INIT_PROC MEMORIA_PRE_2.prc 2, EXIT
# Requiere: KM + MS (>=256 bytes) + KS + CPU + IO
# Config necesaria: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
test_memoria_pre_0() {
    titulo "MEMORIA_PRE_0 — Orquestador de memoria"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1  # dar tiempo al MS para registrarse antes de que lleguen KS y CPU

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_0.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 90  # MEMORIA_PRE_3 termina rápido (SEG_FAULT), PRE_1 y PRE_2 son más lentas

    local fin_count
    fin_count=$(grep -c "Fin de proceso" /tmp/test_ks.log 2>/dev/null || echo 0)
    if [ "$fin_count" -ge 3 ]; then
        ok "MEMORIA_PRE_0 — los 3 procesos terminaron"
    else
        fail "MEMORIA_PRE_0 — solo $fin_count/3 procesos terminaron"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_1 ────────────────────────────
# Descripción: alloc de 64 bytes, STDIN de 8 chars en dirección lógica 0, STDOUT, free
#   NOOP, MEM_ALLOC 0 64, SET AX 0, SET BX 8, STDIN AX BX, (9 NOOPs), STDOUT AX BX,
#   MEM_FREE 0, EXIT
# Requiere: KM + MS + KS + CPU + IO ("STDIN_STDOUT")
# Nota: IO debe leer de stdin. Se puede pasar texto via pipe: echo "texto" | ...
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
test_memoria_pre_1() {
    titulo "MEMORIA_PRE_1 — MEM_ALLOC + STDIN + STDOUT"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_1.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    # IO necesita leer de stdin: le pasamos 8 chars via proceso con pipe
    echo "hola1234" | (cd "$ROOT/io" && exec ./bin/io io.config "STDIN_STDOUT") > /tmp/test_io.log 2>&1 &
    PIDS+=($!)
    sleep 20

    if grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_1 — proceso terminó (ALLOC + STDIN/STDOUT exitosos)"
    else
        fail "MEMORIA_PRE_1 — proceso no terminó"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_2 ────────────────────────────
# Descripción: la más simple de memoria — alloc + una escritura + exit
#   SET EAX 0, SET DI 16, MEM_ALLOC 0 16, MOV_OUT EAX, SET EBX 0, EXIT
# Requiere: KM + MS + KS + CPU (sin IO)
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
# Nota: primera prueba de memoria a habilitar; si MOV_OUT funciona sin SEG_FAULT,
#       la traducción de direcciones entre CPU y KM está bien sincronizada.
test_memoria_pre_2() {
    titulo "MEMORIA_PRE_2 — MEM_ALLOC + MOV_OUT básico"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_2.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    sleep 15

    if grep -q "SEG_FAULT\|SEGFAULT" /tmp/test_ks.log /tmp/test_cpu.log 2>/dev/null; then
        fail "MEMORIA_PRE_2 — SEG_FAULT (SEGMENT_MAX_SIZE inconsistente entre KM y CPU, o PEDIR_CONTEXTO no devuelve tabla de segmentos)"
    elif grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_2 — MEM_ALLOC y MOV_OUT completados sin SEG_FAULT"
    else
        fail "MEMORIA_PRE_2 — proceso no terminó"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_3 ────────────────────────────
# Descripción: prueba compleja de memoria
#   4 MEM_ALLOCs de 32 bytes (seg 0,1,2,3)
#   MOV_OUT AX en 4 direcciones (DI=0, 128, 256, 384)
#   MEM_FREE de seg 0 y 2
#   SLEEP 5000ms
#   MEM_ALLOC de 128 bytes (seg 4) → este es el segmento "grande" que rellena huecos
#   MOV_OUT AX en DI=512
#   MOV_IN BX desde SI=128, MOV_IN CX desde SI=384, MOV_IN DX desde SI=512
#   EXIT
#
# Requiere: KM + MS (>=256 bytes) + KS + CPU + IO
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
#
# ⚠ SEG_FAULT CONOCIDO (documentado en RESULTADOS.md):
#   El proceso finaliza inmediatamente por SEG_FAULT.
#   Causa: después de MEM_ALLOC 4 128, la tabla de segmentos en CPU tiene los
#   segmentos 1,3,4 activos (0 y 2 fueron liberados). La dirección DI=512
#   con SEGMENT_MAX_SIZE=128 mapea al segmento 4 (512/128=4), desplazamiento=0.
#   El segmento 4 recién fue creado y tiene base asignada por KM, pero la CPU
#   usa su propia copia de la tabla (que obtuvo vía PEDIR_CONTEXTO al arrancar).
#   Si GUARDAR_CONTEXTO y PEDIR_CONTEXTO no actualizan la tabla de segmentos
#   después de cada MEM_ALLOC/MEM_FREE, la CPU opera con una tabla vieja y
#   traducir_direccion() falla para las nuevas direcciones.
#
#   Solución: PEDIR_CONTEXTO debe incluir la tabla de segmentos actualizada,
#   y GUARDAR_CONTEXTO/MEM_ALLOC en KM deben actualizarla correctamente.
test_memoria_pre_3() {
    titulo "MEMORIA_PRE_3 — Prueba compleja (SEG_FAULT conocido)"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_3.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 20

    if grep -q "SEG_FAULT\|SEGFAULT" /tmp/test_ks.log /tmp/test_cpu.log 2>/dev/null; then
        fail "MEMORIA_PRE_3 — SEG_FAULT detectado (tabla de segmentos no sincronizada, ver comentario)"
    elif grep -q "Fin de proceso" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_3 — proceso terminó sin SEG_FAULT"
    else
        fail "MEMORIA_PRE_3 — proceso no terminó"
    fi

    limpiar
}


# ────────────────────────────────────────────────────────────────────────────────
# PRUEBA EXTRA — HERENCIA DE PRIORIDADES
# ────────────────────────────────────────────────────────────────────────────────
#
# Escenario:
#   - HERENCIA_A (prioridad 3, baja): toma MUTEX1, duerme 3s, lo libera, EXIT
#   - HERENCIA_B (prioridad 0, alta): duerme 1s (para que A tome el mutex primero),
#     luego intenta tomar MUTEX1 → queda bloqueado → A hereda prioridad 0
#   - Al liberarse el mutex, A recupera su prioridad original (3)
#
# Qué se verifica:
#   1. Al menos 2 logs "Cambio de prioridad" en KS (herencia + restauración)
#   2. Los 3 procesos terminan (orquestador + A + B)
#
# Requiere: KM + KS (CMN con al menos 4 colas) + CPU + IO (para SLEEP)
# Config: PLANIFICATION_ALGORITHM=CMN, RECURSOS=[MUTEX1,...], QUEUE_PREEMPTION=TRUE
# Tiempo esperado: ~15 segundos
# ────────────────────────────────────────────────────────────────────────────────
test_herencia_prioridades() {
    titulo "HERENCIA DE PRIORIDADES — Mutex entre proceso baja y alta prioridad"

    iniciar_km
    if ! esperar_puerto 8000 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/HERENCIA_ORQ.prc"
    if ! esperar_puerto 7000 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "STDIN_STDOUT"
    sleep 20

    local cambios fin_count
    cambios=$(grep -c "Cambio de prioridad" /tmp/test_ks.log 2>/dev/null || echo 0)
    fin_count=$(grep -c "finalizó su ejecución" /tmp/test_ks.log 2>/dev/null || echo 0)

    if [ "$cambios" -ge 2 ] && [ "$fin_count" -ge 3 ]; then
        ok "Herencia de prioridades — $cambios cambios detectados, $fin_count/3 procesos terminaron"
    elif [ "$cambios" -ge 2 ]; then
        fail "Herencia detectada ($cambios cambios) pero solo $fin_count/3 procesos terminaron"
    elif [ "$fin_count" -ge 3 ]; then
        fail "Los 3 procesos terminaron pero no se detectó herencia ($cambios cambios de prioridad en KS log)"
    else
        fail "Sin herencia ($cambios cambios) y solo $fin_count/3 procesos terminaron"
    fi

    limpiar
}


# ── Menú principal ───────────────────────────────────────────

echo -e "${AZUL}"
echo "  ╔══════════════════════════════════════════╗"
echo "  ║     TP SO R2D2 — Módulo de Testeo        ║"
echo "  ╚══════════════════════════════════════════╝"
echo -e "${RESET}"
info "Directorio raíz: $ROOT"
info "Pruebas oficiales: $PRUEBAS"
echo ""

# ── Tests que corren siempre ─────────────────────────────────
test_configs
test_compilacion

# ── Tests de conectividad ────────────────────────────────────
test_km_inicia
test_ms_conecta_km
test_ks_conecta_km
test_cpu_conecta
test_io_conecta
test_ms_servidor

# ── Pruebas oficiales — Planificación ────────────────────────
test_plani_pre_2
test_plani_pre_3
test_plani_pre_1
test_plani_pre_0

# ── Prueba extra ─────────────────────────────────────────────
test_herencia_prioridades

# ── Pruebas oficiales — Memoria ──────────────────────────────
test_memoria_pre_2
test_memoria_pre_1
test_memoria_pre_3
test_memoria_pre_0

# ── Resumen ──────────────────────────────────────────────────
echo ""
echo -e "${AZUL}  ═══════════════════════════════════════════${RESET}"
printf  "    Resultado: ${VERDE}%d OK${RESET}   ${ROJO}%d FAIL${RESET}   ${AMARILLO}%d SKIP${RESET}\n" \
        "$TESTS_OK" "$TESTS_FAIL" "$TESTS_SKIP"
echo -e "${AZUL}  ═══════════════════════════════════════════${RESET}"
echo ""
echo -e "  ${AZUL}Logs en:${RESET} /tmp/test_km.log  /tmp/test_ks.log  /tmp/test_cpu.log"
echo -e "           /tmp/test_ms.log  /tmp/test_io.log"
echo ""
