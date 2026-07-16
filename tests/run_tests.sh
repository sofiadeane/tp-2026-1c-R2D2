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

# ── Leer parámetros de config (no hardcodear puertos ni delays) ──
PUERTO_KM=$(grep "^PUERTO_ESCUCHA" "$ROOT/kernel_memory/kernel_memory.config" 2>/dev/null | cut -d= -f2 | tr -d ' ')
PUERTO_KS=$(grep "^PUERTO_ESCUCHA" "$ROOT/kernel_scheduler/src/scheduler.config" 2>/dev/null | cut -d= -f2 | tr -d ' ')
INSTRUCTION_DELAY=$(grep "^INSTRUCTION_DELAY" "$ROOT/kernel_memory/kernel_memory.config" 2>/dev/null | cut -d= -f2 | tr -d ' ')
PUERTO_KM=${PUERTO_KM:-8000}
PUERTO_KS=${PUERTO_KS:-7000}
INSTRUCTION_DELAY=${INSTRUCTION_DELAY:-500}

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

ok()   { echo -e "  ${VERDE}[OK]${RESET}   $1"; TESTS_OK=$((TESTS_OK+1)); mostrar_logs; }
fail() { echo -e "  ${ROJO}[FAIL]${RESET} $1"; TESTS_FAIL=$((TESTS_FAIL+1)); mostrar_logs; }
skip() { echo -e "  ${AMARILLO}[SKIP]${RESET} $1"; TESTS_SKIP=$((TESTS_SKIP+1)); }
info() { echo -e "  ${AZUL}[INFO]${RESET} $1"; }
titulo() { echo -e "\n${AZUL}═══ $1 ═══${RESET}"; }

# Muestra las líneas INFO/WARNING/ERROR de cada log, indentadas con 2 espacios.
# Se llama automáticamente después de cada ok() y fail().
mostrar_logs() {
    local -A archivos=([KM]=/tmp/test_km.log [KS]=/tmp/test_ks.log [CPU]=/tmp/test_cpu.log [MS]=/tmp/test_ms.log [IO]=/tmp/test_io.log [IO2]=/tmp/test_io2.log)
    local orden=(KM KS CPU MS IO IO2)
    for modulo in "${orden[@]}"; do
        local f="${archivos[$modulo]}"
        [ -f "$f" ] || continue
        # solo mostrar si el archivo tiene al menos una línea relevante
        grep -q "\[INFO\]\|\[WARNING\]\|\[ERROR\]" "$f" 2>/dev/null || continue
        echo -e "  ${AZUL}── $modulo ──${RESET}"
        grep "\[INFO\]\|\[WARNING\]\|\[ERROR\]" "$f" | while IFS= read -r linea; do
            echo "    $linea"
        done
    done
}

# Mata todos los procesos del test actual y libera los puertos
limpiar() {
    for pid in "${PIDS[@]}"; do
        kill "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
    done
    PIDS=()
    rm -f /tmp/test_io2.log  # log temporal del segundo módulo IO (solo en MEMORIA_PRE_0)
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

    # Advertir si INSTRUCTION_DELAY es grande (afecta duracion de todos los tests)
    info "INSTRUCTION_DELAY=$INSTRUCTION_DELAY ms — PLANI_PRE_2 tardará ~$(( 152 * INSTRUCTION_DELAY / 1000 + 20 ))s, PLANI_PRE_3 ~$(( 44 * INSTRUCTION_DELAY / 1000 + 20 ))s"
    if [ "$INSTRUCTION_DELAY" -ge 200 ]; then
        info "ATENCION: INSTRUCTION_DELAY alto → tests lentos. Para pruebas rápidas: INSTRUCTION_DELAY=50 en kernel_memory.config"
    fi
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
    titulo "Conectividad — Kernel Memory levanta en puerto $PUERTO_KM"

    iniciar_km

    if esperar_puerto "$PUERTO_KM" 12; then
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
    if ! esperar_puerto "$PUERTO_KM" 12; then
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
    if ! esperar_puerto "$PUERTO_KM" 12; then
        fail "KM no levantó"
        limpiar; return
    fi

    # Usamos PLANI_PRE_2 como proceso inicial (el más simple, sin IO)
    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then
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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    sleep 2

    local hs_ks hs_km
    hs_ks=$(grep "Handshake exitoso con kernel scheduler" /tmp/test_cpu.log 2>/dev/null | wc -l)
    hs_km=$(grep "Handshake exitoso con kernel memory"    /tmp/test_cpu.log 2>/dev/null | wc -l)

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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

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
# ESTADO: IMPLEMENTADO. KM responde PEDIR_INSTRUCCIONES, PEDIR_CONTEXTO y GUARDAR_CONTEXTO.
#
# TIMEOUT: depende de INSTRUCTION_DELAY en kernel_memory.config (actualmente $INSTRUCTION_DELAY ms).
#   - PLANI_PRE_2 (~152 fetches): ~$(( 152 * INSTRUCTION_DELAY / 1000 ))s solo de KM + overhead
#   - PLANI_PRE_3 (~44 fetches): ~$(( 44 * INSTRUCTION_DELAY / 1000 ))s + 4×SLEEP 100ms
#   - PLANI_PRE_1 (~7 fetches + 2×SLEEP 20s): ~$(( 7 * INSTRUCTION_DELAY / 1000 + 40 ))s
#   Si los tests fallan por timeout, revisar INSTRUCTION_DELAY en kernel_memory.config.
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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_0.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "SLEEP"
    # Con 1 CPU y CMN: ORQ(6) + PRE_3(44) + PRE_2×2(304) + PRE_1×2(14) = 368 fetches + 40s sleep
    sleep $(( 368 * INSTRUCTION_DELAY / 1000 + 70 ))

    local fin_count
    fin_count=$(grep -E "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null | wc -l)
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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_1.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "SLEEP"
    # 7 fetches de instrucciones + 2×SLEEP 20000ms
    sleep $(( 7 * INSTRUCTION_DELAY / 1000 + 48 ))

    if grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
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
# Tiempo esperado: ~152 × INSTRUCTION_DELAY/1000 segundos (SET AX 50, luego 50 iter × 3 fetch + EXIT)
# Resultado esperado: FIN_PROCESO en log de KS
test_plani_pre_2() {
    titulo "PLANI_PRE_2 — Bucle CPU puro (50 iteraciones)"

    iniciar_km
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_2.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    # ~152 fetches de instrucciones
    sleep $(( 152 * INSTRUCTION_DELAY / 1000 + 20 ))

    if grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
        ok "PLANI_PRE_2 — 50 iteraciones completadas, proceso terminó"
    else
        fail "PLANI_PRE_2 — proceso no terminó (fetches en CPU: $(grep 'FETCH' /tmp/test_cpu.log 2>/dev/null | wc -l | tr -d ' ') fetches)"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: PLANI_PRE_3 ──────────────────────────────
# Descripción: sets de todos los registros (AX,BX,CX,DX,EAX,EBX,ECX,EDX,SI,DI)
#              intercalados con SLEEP 100ms, repetidos 4 veces. EXIT.
# Requiere: KM + KS + CPU + IO (para SLEEP)
# Tiempo esperado: ~44 × INSTRUCTION_DELAY/1000 s + 3×SLEEP 100ms (4 bloques de 10 SETs + EXIT)
# Resultado esperado: FIN_PROCESO, todos los registros guardados correctamente en KM
test_plani_pre_3() {
    titulo "PLANI_PRE_3 — Todos los registros + SLEEP breve (4 repeticiones)"

    iniciar_km
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/PLANI_PRE_3.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "SLEEP"
    # ~44 fetches + 3×SLEEP 100ms
    sleep $(( 44 * INSTRUCTION_DELAY / 1000 + 20 ))

    if grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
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
# ESTADO: IMPLEMENTADO en KM. Requieren además MEM_ALLOC/MEM_FREE en KS y Memory Stick.
#
# PRE-CONDICIONES:
#   - SCRIPTS_BASEPATH en kernel_memory.config apunta al directorio de .prc (test_configs lo verifica)
#   - SEGMENT_MAX_SIZE=128 en kernel_memory.config Y cpu.config (test_configs lo verifica)
#   - IP=127.0.0.1 en memory_stick.config (test_configs lo verifica)
#   - KS maneja MEM_ALLOC y MEM_FREE (los reenvía a KM y devuelve la respuesta a CPU)
#
# ⚠ SEG_FAULT conocido en MEMORIA_PRE_1 (prueba compleja): después de MEM_FREE 0 y 2 y
#   un nuevo MEM_ALLOC 4 128, la CPU usa una tabla de segmentos vieja si PEDIR_CONTEXTO
#   no la actualiza por quantum. Causa: traducir_direccion() falla para segmentos nuevos.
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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1  # dar tiempo al MS para registrarse antes de que lleguen KS y CPU

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_0.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    # PRE_1 necesita SLEEP, PRE_2 necesita STDIN/STDOUT: arrancar ambos módulos
    iniciar_io "SLEEP"
    echo "hola1234" | (cd "$ROOT/io" && exec ./bin/io io.config "STDIN_STDOUT") > /tmp/test_io2.log 2>&1 &
    PIDS+=($!)
    # PRE_1 es la más lenta: 28 fetches + SLEEP 5000ms
    sleep $(( (28 + 22 + 6) * INSTRUCTION_DELAY / 1000 + 30 ))

    local fin_count
    fin_count=$(grep -E "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null | wc -l)
    if [ "$fin_count" -ge 3 ]; then
        ok "MEMORIA_PRE_0 — los 3 procesos terminaron"
    else
        fail "MEMORIA_PRE_0 — solo $fin_count/3 procesos terminaron"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_1 ────────────────────────────
# Descripción: prueba compleja de memoria (28 instrucciones)
#   4×MEM_ALLOC 32 bytes (seg 0-3), 4×MOV_OUT, MEM_FREE 0 y 2, SLEEP 5000,
#   MEM_ALLOC 4 128, MOV_OUT DI=512, 3×MOV_IN, EXIT
# Requiere: KM + MS (>=256 bytes) + KS + CPU + IO (para SLEEP)
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
# ⚠ SEG_FAULT conocido si PEDIR_CONTEXTO no actualiza tabla de segmentos por quantum
test_memoria_pre_1() {
    titulo "MEMORIA_PRE_1 — 4 allocs + MOV_OUTs + free + SLEEP + MOV_INs"

    iniciar_km
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_1.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "SLEEP"  # necesario para SLEEP
    # ~28 fetches + SLEEP 5000ms
    sleep $(( 28 * INSTRUCTION_DELAY / 1000 + 15 ))

    if grep -q "SEG_FAULT\|SEGFAULT" /tmp/test_ks.log /tmp/test_cpu.log 2>/dev/null; then
        fail "MEMORIA_PRE_1 — SEG_FAULT (tabla de segmentos no sincronizada entre KM y CPU)"
    elif grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_1 — proceso terminó sin SEG_FAULT"
    else
        fail "MEMORIA_PRE_1 — proceso no terminó"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_2 ────────────────────────────
# Descripción: alloc de 64 bytes, STDIN de 8 chars en dirección lógica 0, STDOUT, free (22 instrucciones)
#   NOOP, MEM_ALLOC 0 64, SET AX 0, SET BX 8, STDIN AX BX, (11 NOOPs), STDOUT AX BX, MEM_FREE 0, EXIT
# Requiere: KM + MS + KS + CPU + IO con stdin (echo "hola1234" | io)
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
test_memoria_pre_2() {
    titulo "MEMORIA_PRE_2 — MEM_ALLOC + STDIN + STDOUT + MEM_FREE"

    iniciar_km
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_2.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    # STDIN AX BX necesita IO con stdin; sin IO el proceso queda bloqueado esperando
    echo "hola1234" | (cd "$ROOT/io" && exec ./bin/io io.config "STDIN_STDOUT") > /tmp/test_io.log 2>&1 &
    PIDS+=($!)
    # ~22 fetches
    sleep $(( 22 * INSTRUCTION_DELAY / 1000 + 20 ))

    if grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_2 — proceso terminó (ALLOC + STDIN/STDOUT + FREE exitosos)"
    else
        fail "MEMORIA_PRE_2 — proceso no terminó"
    fi

    limpiar
}


# ── PRUEBA OFICIAL: MEMORIA_PRE_3 ────────────────────────────
# Descripción: prueba simple de memoria (6 instrucciones)
#   SET EAX 0, SET DI 16, MEM_ALLOC 0 16, MOV_OUT EAX, SET EBX 0, EXIT
# Requiere: KM + MS + KS + CPU (sin IO)
# Config: SEGMENT_MAX_SIZE=128, SCRIPTS_BASEPATH correcto, IP MS=127.0.0.1
# Nota: la más simple de memoria — si MOV_OUT funciona sin SEG_FAULT, la traducción
#       de direcciones entre CPU y KM está bien sincronizada.
test_memoria_pre_3() {
    titulo "MEMORIA_PRE_3 — alloc + MOV_OUT simple (6 instrucciones)"

    iniciar_km
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ms
    sleep 1

    iniciar_ks "$PRUEBAS/MEMORIA_PRE_3.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    # ~6 fetches, sin IO
    sleep $(( 6 * INSTRUCTION_DELAY / 1000 + 15 ))

    if grep -q "SEG_FAULT\|SEGFAULT" /tmp/test_ks.log /tmp/test_cpu.log 2>/dev/null; then
        fail "MEMORIA_PRE_3 — SEG_FAULT (SEGMENT_MAX_SIZE inconsistente entre KM y CPU)"
    elif grep -qE "Fin de proceso|finalizó su ejecución" /tmp/test_ks.log 2>/dev/null; then
        ok "MEMORIA_PRE_3 — alloc + MOV_OUT completados sin SEG_FAULT"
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
    if ! esperar_puerto "$PUERTO_KM" 12; then fail "KM no levantó"; limpiar; return; fi

    iniciar_ks "$PRUEBAS/HERENCIA_ORQ.prc"
    if ! esperar_puerto "$PUERTO_KS" 12; then fail "KS no levantó"; limpiar; return; fi

    iniciar_cpu 1
    iniciar_io "SLEEP"
    # ORQ(3) + HERENCIA_A(4) + HERENCIA_B(3) = 10 fetches + SLEEP 3000ms + SLEEP 1000ms
    sleep $(( 10 * INSTRUCTION_DELAY / 1000 + 12 ))

    local cambios fin_count
    cambios=$(grep "Cambio de prioridad" /tmp/test_ks.log 2>/dev/null | wc -l)
    fin_count=$(grep "finalizó su ejecución" /tmp/test_ks.log 2>/dev/null | wc -l)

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
