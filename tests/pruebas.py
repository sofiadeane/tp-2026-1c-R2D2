#!/usr/bin/env python3
"""Pruebas de punta a punta: levanta los modulos reales en puertos propios y mira que pasa.

Uso: python3 tests/pruebas.py [filtro ...]      (los binarios ya tienen que estar compilados)
Cada prueba corre en una carpeta temporal, con configs y scripts generados aca.
"""
import concurrent.futures as cf
import os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, time

RAIZ = os.environ.get("RAIZ", os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ESPERA = float(os.environ.get("ESPERA", "20"))   # segundos maximos por prueba
CPU, KS, SWAP, MEMSTICK, IO = 1, 2, 3, 4, 5      # t_modulo
LEER_MEMORIA, ESCRIBIR_MEMORIA, INICIAR_PROCESO, PEDIR_CONTEXTO = 8, 9, 2, 15   # op_code


class Sistema:
    """Un TP completo corriendo. Se usa con `with` para que nunca queden procesos sueltos."""

    def __init__(self, n, scripts, ks=None, km=None, sticks=(256,), swap=True, cpus=1,
                 ios=("SLEEP", "STDIN", "STDOUT"), entrada="", inicial="inicial"):
        self.dir = tempfile.mkdtemp(prefix="r2d2_")
        self.puerto_km, self.puerto_ks, self.puerto_ms = 20000 + n * 20, 20001 + n * 20, 20002 + n * 20
        self.procs, self.args = {}, (sticks, swap, cpus, ios, entrada, inicial)
        os.mkdir(self.ruta("scripts"))
        for nombre, texto in scripts.items():
            with open(self.ruta("scripts", nombre), "w") as f:
                f.write("\n".join(l.strip() for l in texto.strip().splitlines()) + "\n")
        self.cfg_km = dict(PUERTO_ESCUCHA=self.puerto_km, LOG_LEVEL="INFO", SEGMENT_MAX_SIZE=128,
                           ALLOCATION_STRATEGY="BEST", INSTRUCTION_DELAY=1, COMPACTION_DELAY=50,
                           SCRIPTS_BASEPATH=self.ruta("scripts")) | (km or {})
        self.cfg_ks = dict(LOG_LEVEL="INFO", PLANIFICATION_ALGORITHM="CMN", QUEUES_ALGORITHMS="[FIFO,RR,FIFO,RR]",
                           RR_QUANTUM=40, QUEUE_PREEMPTION="TRUE", SUSPENSION_TIMEOUT=60000,
                           PUERTO_ESCUCHA=self.puerto_ks, IP_KERNEL_MEMORY="127.0.0.1",
                           PUERTO_KERNEL_MEMORY=self.puerto_km) | (ks or {})

    def ruta(self, *p):
        return os.path.join(self.dir, *p)

    def config(self, nombre, valores):
        with open(self.ruta(nombre), "w") as f:
            f.writelines(f"{k}={v}\n" for k, v in valores.items())
        return self.ruta(nombre)

    def lanzar(self, nombre, modulo, *args, entrada=""):
        cwd = self.ruta(nombre)
        os.mkdir(cwd)
        with open(self.ruta(nombre + ".in"), "w") as f:
            f.write(entrada)
        self.procs[nombre] = subprocess.Popen(
            [os.path.join(RAIZ, modulo, "bin", modulo), *map(str, args)], cwd=cwd,
            stdin=open(self.ruta(nombre + ".in")), stdout=open(self.ruta(nombre + ".out"), "w"),
            stderr=subprocess.STDOUT)

    def salida(self, nombre):
        with open(self.ruta(nombre + ".out"), errors="replace") as f:
            return re.sub(r"\x1b\[[0-9;]*m", "", f.read())

    def esperar_texto(self, nombre, texto, segundos=8):
        fin = time.time() + segundos
        while time.time() < fin:
            if texto in self.salida(nombre):
                return True
            time.sleep(0.02)
        return False

    def __enter__(self):
        sticks, swap, cpus, ios, entrada, inicial = self.args
        km = dict(IP_KMEM="127.0.0.1", PUERTO_KMEM=self.puerto_km, LOG_LEVEL="INFO")
        self.lanzar("km", "kernel_memory", self.config("km.config", self.cfg_km))
        self.esperar_texto("km", "Servidor escuchando")
        if swap:
            cfg = self.config("swap.config", km | dict(SWAP_FILE_PATH=self.ruta("swap.bin"),
                                                       SWAP_FILE_SIZE=2048, BLOCK_SIZE=64))
            self.lanzar("swap", "swap", cfg)
            self.esperar_texto("km", "SWAP conectado")
        for i, tam in enumerate(sticks):
            cfg = self.config(f"ms{i}.config", km | dict(IP="127.0.0.1", PUERTO_ESCUCHA=self.puerto_ms + i,
                                                         MEMORY_DELAY=0))
            self.lanzar(f"ms{i}", "memory_stick", cfg, tam)
            self.esperar_texto(f"ms{i}", "Servidor escuchando")
        self.lanzar("ks", "kernel_scheduler", self.config("ks.config", self.cfg_ks), inicial)
        self.esperar_texto("ks", "Se crea el proceso")
        cfg = self.config("io.config", dict(IP_KERNEL="127.0.0.1", PUERTO_KERNEL=self.puerto_ks, LOG_LEVEL="INFO"))
        for nombre in ios:
            self.lanzar(f"io_{nombre}", "io", cfg, nombre, entrada=entrada)
            self.esperar_texto(f"io_{nombre}", "Handshake exitoso")
        cfg = self.config("cpu.config", dict(
            IP_KSCHEDULER="127.0.0.1", PUERTO_KSCHEDULER=self.puerto_ks, PUERTO_KINTERRUPT=self.puerto_ks,
            IP_KMEMORY="127.0.0.1", PUERTO_KMEMORY=self.puerto_km, LOG_LEVEL="INFO",
            SEGMENT_MAX_SIZE=self.cfg_km["SEGMENT_MAX_SIZE"]))
        for i in range(cpus):
            self.lanzar(f"cpu{i}", "cpu", cfg, i)
        return self

    def __exit__(self, *_):
        for p in self.procs.values():
            if p.poll() is None:
                p.kill()
            p.wait()
        if not os.environ.get("CONSERVAR"):
            shutil.rmtree(self.dir, ignore_errors=True)

    def finalizados(self):
        return {int(p): m for p, m in re.findall(r"## \((\d+)\) finalizó su ejecución con motivo de (\S+)",
                                                self.salida("ks"))}

    def caidos(self):
        return [f"{n} ({signal.Signals(-p.returncode).name if p.returncode < 0 else 'exit %d' % p.returncode})"
                for n, p in self.procs.items() if p.poll() is not None]

    def esperar_fin(self, esperados):
        """Espera a que terminen los PIDs indicados, con ese motivo, y que nadie se haya caido."""
        fin = time.time() + ESPERA
        while time.time() < fin and not self.caidos() and not set(esperados) <= set(self.finalizados()):
            time.sleep(0.05)
        time.sleep(0.3)
        assert not self.caidos(), f"se cayo: {', '.join(self.caidos())}"
        assert self.finalizados() == esperados, f"finalizados {self.finalizados()}, se esperaba {esperados}"

    # --- cliente hostil ---
    def conectar(self, puerto, *enteros):
        s = socket.create_connection(("127.0.0.1", puerto), timeout=3)
        s.sendall(struct.pack(f"<{len(enteros)}i", *enteros))
        return s

    def sigue_vivo(self, *nombres, segundos=1.0):
        fin = time.time() + segundos
        while time.time() < fin and not self.caidos():
            time.sleep(0.05)
        assert not self.caidos(), f"se cayo: {', '.join(self.caidos())}"


PRUEBAS = []


def prueba(f):
    PRUEBAS.append(f)
    return f


# ------------------------------------------------------------------ funcionales
@prueba
def ejecucion_basica(n):
    with Sistema(n, {"inicial": """
            SET AX 5
            SET BX 1
            SUB AX BX
            JNZ AX 2
            MEM_ALLOC 0 64
            SET EAX 1145258561
            MOV_OUT EAX
            MOV_IN EBX
            SET SI 0
            SET CX 4
            STDOUT SI CX
            EXIT"""}) as s:
        s.esperar_fin({0: "EXIT"})
        assert "ABCD" in s.salida("io_STDOUT"), "STDOUT no imprimio lo escrito en memoria"


@prueba
def segmento_repartido_en_dos_memory_sticks(n):
    with Sistema(n, {"inicial": """
            MEM_ALLOC 0 40
            SET DI 14
            SET EAX 1145258561
            MOV_OUT EAX
            SET SI 14
            SET DI 30
            SET CX 4
            COPY_MEM CX
            STDOUT DI CX
            EXIT"""}, sticks=(16, 16, 32)) as s:
        s.esperar_fin({0: "EXIT"})
        assert "ABCD" in s.salida("io_STDOUT")


@prueba
def direccion_invalida_termina_en_segfault(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 8\nSET DI 8\nMOV_OUT AX\nEXIT"}) as s:
        s.esperar_fin({0: "SEG_FAULT"})


@prueba
def compactacion_conserva_los_datos(n):
    with Sistema(n, {"inicial": """
            MEM_ALLOC 0 32
            MEM_ALLOC 1 32
            MEM_ALLOC 2 32
            MEM_ALLOC 3 32
            SET DI 128
            SET EAX 1145258561
            MOV_OUT EAX
            MEM_FREE 0
            MEM_FREE 2
            MEM_ALLOC 4 64
            SET SI 128
            SET CX 4
            STDOUT SI CX
            EXIT"""}, sticks=(128,)) as s:
        s.esperar_fin({0: "EXIT"})
        assert "Fin de compactación" in s.salida("km")
        assert "ABCD" in s.salida("io_STDOUT")


@prueba
def suspension_y_vuelta_conserva_los_datos(n):
    with Sistema(n, {"inicial": """
            MEM_ALLOC 0 100
            SET DI 70
            SET EAX 1145258561
            MOV_OUT EAX
            SLEEP 600
            SET SI 70
            SET CX 4
            STDOUT SI CX
            EXIT"""}, ks=dict(SUSPENSION_TIMEOUT=150)) as s:
        s.esperar_fin({0: "EXIT"})
        assert "SUSP_BLOCK" in s.salida("ks")
        assert "ABCD" in s.salida("io_STDOUT")


@prueba
def stdin_escribe_en_memoria(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 16\nSET SI 2\nSET CX 5\nSTDIN SI CX\nSTDOUT SI CX\nEXIT"},
                 entrada="HOLAS\n") as s:
        s.esperar_fin({0: "EXIT"})
        assert "HOLAS" in s.salida("io_STDOUT")


@prueba
def sin_memoria_espera_a_que_otro_libere(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 100\nINIT_PROC otro 1\nSLEEP 400\nEXIT",
                     "otro": "MEM_ALLOC 0 100\nMEM_FREE 0\nEXIT"}, sticks=(128,)) as s:
        s.esperar_fin({0: "EXIT", 1: "EXIT"})


@prueba
def mutex_disputado_entre_dos_cpus(n):
    with Sistema(n, {"inicial": "MUTEX_CREATE M\nINIT_PROC p 1\nINIT_PROC p 2\nINIT_PROC p 3\nINIT_PROC p 1\nEXIT",
                     "p": "SET AX 15\nSET BX 1\nMUTEX_LOCK M\nNOOP\nNOOP\nMUTEX_UNLOCK M\nSUB AX BX\nJNZ AX 2\nEXIT"},
                 cpus=2) as s:
        s.esperar_fin({i: "EXIT" for i in range(5)})


@prueba
def muchos_procesos_en_tres_cpus(n):
    with Sistema(n, {"inicial": "INIT_PROC a 1\nINIT_PROC b 1\nINIT_PROC a 2\nINIT_PROC b 3\nINIT_PROC a 3\nINIT_PROC b 1\nEXIT",
                     "a": "SET AX 30\nSET BX 1\nNOOP\nSUB AX BX\nJNZ AX 2\nMEM_ALLOC 0 16\nMOV_OUT AX\nMEM_FREE 0\nEXIT",
                     "b": "SLEEP 20\nMEM_ALLOC 0 32\nSLEEP 20\nMOV_IN AX\nSLEEP 20\nEXIT"},
                 cpus=3, sticks=(128,), ks=dict(RR_QUANTUM=15)) as s:
        s.esperar_fin({i: "EXIT" for i in range(7)})


@prueba
def algoritmo_rr_ignora_las_prioridades(n):
    with Sistema(n, {"inicial": "INIT_PROC p 1\nINIT_PROC p 3\nEXIT", "p": "NOOP\nNOOP\nEXIT"},
                 ks=dict(PLANIFICATION_ALGORITHM="RR")) as s:
        s.esperar_fin({0: "EXIT", 1: "EXIT", 2: "EXIT"})


@prueba
def dos_cpus_piden_memoria_durante_una_compactacion(n):
    p = """MEM_ALLOC 0 32
            MEM_ALLOC 1 16
            MEM_FREE 0
            MEM_ALLOC 2 48
            MOV_OUT AX
            MEM_FREE 1
            MEM_ALLOC 3 32
            MEM_FREE 2
            EXIT"""
    with Sistema(n, {"inicial": "INIT_PROC p 1\nINIT_PROC p 1\nINIT_PROC p 1\nINIT_PROC p 1\nEXIT",
                     "p": p.replace("MOV_OUT AX", "NOOP")}, cpus=3, sticks=(192,)) as s:
        s.esperar_fin({i: "EXIT" for i in range(5)})


@prueba
def memory_stick_conectado_con_las_cpus_andando(n):
    with Sistema(n, {"inicial": """
            MEM_ALLOC 0 16
            SLEEP 700
            MEM_ALLOC 1 16
            SET DI 128
            SET EAX 1145258561
            MOV_OUT EAX
            SET SI 128
            SET CX 4
            STDOUT SI CX
            EXIT"""}, sticks=(16,)) as s:
        assert s.esperar_texto("ks", "SLEEP 700")
        cfg = s.config("tarde.config", dict(IP_KMEM="127.0.0.1", PUERTO_KMEM=s.puerto_km, LOG_LEVEL="INFO",
                                            IP="127.0.0.1", PUERTO_ESCUCHA=s.puerto_ms + 9, MEMORY_DELAY=0))
        s.lanzar("ms_tarde", "memory_stick", cfg, 64)
        s.esperar_fin({0: "EXIT"})
        assert "ABCD" in s.salida("io_STDOUT")


@prueba
def proceso_que_termina_suelta_sus_mutex(n):
    with Sistema(n, {"inicial": "MUTEX_CREATE M\nINIT_PROC a 1\nINIT_PROC b 1\nEXIT",
                     "a": "MUTEX_LOCK M\nSLEEP 100\nEXIT", "b": "SLEEP 30\nMUTEX_LOCK M\nMUTEX_UNLOCK M\nEXIT"},
                 cpus=2) as s:
        s.esperar_fin({0: "EXIT", 1: "EXIT", 2: "EXIT"})


@prueba
def perder_un_memory_stick_es_bsod(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 100\nINIT_PROC p 1\nSLEEP 5000\nEXIT", "p": "MEM_ALLOC 0 100\nEXIT"},
                 sticks=(128,)) as s:
        assert s.esperar_texto("ks", "SUSP_READY") and s.esperar_texto("ks", "SLEEP 5000")
        s.procs["ms0"].kill()
        assert s.procs["ks"].wait(timeout=6) == 1
        assert s.finalizados() == {0: "BSOD", 1: "BSOD"}, s.finalizados()


@prueba
def cpu_que_se_cae_no_deja_al_sistema_colgado(n):
    with Sistema(n, {"inicial": "INIT_PROC eterno 1\nINIT_PROC p 2\nEXIT", "eterno": "NOOP\nSET PC 0",
                     "p": "NOOP\nEXIT"}) as s:
        assert s.esperar_texto("ks", "(1) Pasa del estado READY al estado EXEC")
        s.procs.pop("cpu0").kill()
        time.sleep(0.2)
        s.lanzar("cpu_nueva", "cpu", s.ruta("cpu.config"), 5)
        s.esperar_fin({0: "EXIT", 1: "CPU_DESCONECTADA", 2: "EXIT"})


@prueba
def io_que_se_cae_no_deja_procesos_colgados(n):
    with Sistema(n, {"inicial": "INIT_PROC p 1\nSLEEP 3000\nEXIT", "p": "SLEEP 3000\nEXIT"}) as s:
        assert s.esperar_texto("ks", "(1) - SLEEP 3000")
        s.procs.pop("io_SLEEP").kill()
        s.esperar_fin({0: "IO_DESCONECTADA", 1: "IO_DESCONECTADA"})


# ------------------------------------------------------------------ errores de los scripts
@prueba
def mutex_inexistente_no_cuelga_la_cpu(n):
    with Sistema(n, {"inicial": "INIT_PROC malo 1\nINIT_PROC bueno 2\nEXIT",
                     "malo": "MUTEX_LOCK NOEXISTE\nEXIT", "bueno": "NOOP\nEXIT"}) as s:
        s.esperar_fin({0: "EXIT", 1: "MUTEX_INEXISTENTE", 2: "EXIT"})


@prueba
def prioridad_negativa_se_rechaza(n):
    with Sistema(n, {"inicial": "INIT_PROC p -1\nINIT_PROC p 9\nINIT_PROC p 1\nEXIT", "p": "NOOP\nEXIT"}) as s:
        s.esperar_fin({0: "EXIT", 1: "PRIORIDAD_INVALIDA", 2: "PRIORIDAD_INVALIDA", 3: "EXIT"})


@prueba
def script_inexistente_o_roto_no_tira_el_sistema(n):
    with Sistema(n, {"inicial": "INIT_PROC noexiste 1\nINIT_PROC sinexit 1\nINIT_PROC roto 1\nINIT_PROC vacia 1\nINIT_PROC ok 1\nEXIT",
                     "sinexit": "NOOP", "roto": "SET AX\nEXIT", "vacia": "NOOP\n\nNOOP\nEXIT", "ok": "NOOP\nEXIT"}) as s:
        s.esperar_fin({0: "EXIT", 1: "SCRIPT_INVALIDO", 2: "INSTRUCCION_INVALIDA", 3: "INSTRUCCION_INVALIDA",
                       4: "EXIT", 5: "EXIT"})


@prueba
def overflow_no_saltea_el_limite_del_segmento(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 16\nSET SI 8\nSET DI 8\nSET EAX -4\nCOPY_MEM EAX\nEXIT"}) as s:
        s.esperar_fin({0: "SEG_FAULT"})


@prueba
def stdout_con_tamanio_gigante_no_tira_el_sistema(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 16\nSET SI 8\nSET EAX -4\nSTDOUT SI EAX\nSTDIN SI EAX\nEXIT"}) as s:
        s.esperar_fin({0: "SEG_FAULT"})


@prueba
def path_traversal_se_rechaza(n):
    with Sistema(n, {"inicial": "INIT_PROC ../secreto 1\nINIT_PROC /etc/passwd 1\nEXIT"}) as s:
        with open(s.ruta("secreto"), "w") as f:
            f.write("CLAVE-ULTRA-SECRETA\nEXIT\n")
        s.esperar_fin({0: "EXIT", 1: "SCRIPT_INVALIDO", 2: "SCRIPT_INVALIDO"})
        assert "CLAVE-ULTRA-SECRETA" not in s.salida("km") and "root:" not in s.salida("km"), "KM leyo un archivo ajeno"


@prueba
def varios_procesos_en_la_misma_io(n):
    with Sistema(n, {"inicial": "INIT_PROC p 1\nINIT_PROC p 1\nINIT_PROC p 1\nINIT_PROC p 1\nEXIT",
                     "p": "SLEEP 30\nSLEEP 30\nSLEEP 30\nEXIT"}, cpus=2) as s:
        s.esperar_fin({i: "EXIT" for i in range(5)})


@prueba
def suspension_sin_swap_no_cuelga(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 64\nSET EAX 1145258561\nMOV_OUT EAX\nSLEEP 400\nSET CX 4\nSTDOUT SI CX\nEXIT"}, swap=False,
                 ks=dict(SUSPENSION_TIMEOUT=100)) as s:
        s.esperar_fin({0: "EXIT"})
        assert "ABCD" in s.salida("io_STDOUT")


@prueba
def segmento_mas_grande_que_el_maximo(n):
    with Sistema(n, {"inicial": "MEM_ALLOC 0 9999\nEXIT"}) as s:
        s.esperar_fin({0: "EXIT"})


# ------------------------------------------------------------------ clientes de red hostiles
@prueba
def red_memory_stick_no_lee_fuera_de_rango(n):
    with Sistema(n, {"inicial": "EXIT"}, cpus=0) as s:
        c = s.conectar(s.puerto_ms, CPU, 99)
        c.recv(4)
        c.sendall(struct.pack("<iII", LEER_MEMORIA, 256, 4096))
        try:
            fuga = c.recv(65536)
        except (socket.timeout, ConnectionError):
            fuga = b""
        assert not fuga, f"devolvio {len(fuga)} bytes de memoria ajena"
        s.sigue_vivo()


@prueba
def red_memory_stick_no_escribe_fuera_de_rango(n):
    with Sistema(n, {"inicial": "EXIT"}, cpus=0) as s:
        c = s.conectar(s.puerto_ms, CPU, 99)
        c.recv(4)
        try:
            c.sendall(struct.pack("<iII", ESCRIBIR_MEMORIA, 256, 60000) + b"A" * 60000)
            time.sleep(0.2)
            s.conectar(s.puerto_ms, CPU, 98).recv(4)
        except OSError:
            pass
        s.sigue_vivo()


@prueba
def red_ks_nombre_de_io_gigante(n):
    with Sistema(n, {"inicial": "EXIT"}, cpus=0) as s:
        try:
            s.conectar(s.puerto_ks, IO, 4000).sendall(b"A" * 4000)
        except OSError:
            pass
        s.sigue_vivo()


@prueba
def red_km_ip_de_memory_stick_gigante(n):
    with Sistema(n, {"inicial": "EXIT"}, cpus=0) as s:
        for _ in range(3):
            try:
                c = s.conectar(s.puerto_km, MEMSTICK, 16, 200000)
                c.sendall(b"A" * 200000)
                c.sendall(struct.pack("<i", 100000) + b"B" * 100000)
            except OSError:
                pass
        s.sigue_vivo()


@prueba
def red_km_paquetes_malformados(n):
    with Sistema(n, {"inicial": "EXIT"}, cpus=0) as s:
        for carga in ((PEDIR_CONTEXTO, 0), (PEDIR_CONTEXTO, -5), (PEDIR_CONTEXTO, 8, 0x7fffffff, 0),
                      (PEDIR_CONTEXTO, 0x7fffffff), (PEDIR_CONTEXTO, 8, -4, -4)):
            c = s.conectar(s.puerto_km, CPU, 77, *carga)
            c.close()
        s.sigue_vivo()


@prueba
def red_cliente_mudo_no_bloquea_el_servidor(n):
    with Sistema(n, {"inicial": "NOOP\nEXIT"}, cpus=0) as s:
        mudos = [s.conectar(s.puerto_km), s.conectar(s.puerto_ks), s.conectar(s.puerto_ms)]
        time.sleep(0.2)
        cfg = s.ruta("cpu.config")
        s.lanzar("cpu0", "cpu", cfg, 0)
        s.esperar_fin({0: "EXIT"})
        del mudos


def main():
    filtros = sys.argv[1:]
    elegidas = [p for p in PRUEBAS if not filtros or any(f in p.__name__ for f in filtros)]
    veces = int(os.environ.get("VECES", "1"))
    base = int(os.environ.get("BASE", "0"))

    def correr(par):
        i, p = par
        try:
            p(base + i)
            return p.__name__, None
        except AssertionError as e:
            return p.__name__, str(e) or f"fallo el assert de la linea {e.__traceback__.tb_next.tb_lineno}"
        except Exception as e:
            return p.__name__, f"{type(e).__name__}: {e}"

    fallas = 0
    with cf.ThreadPoolExecutor(int(os.environ.get("HILOS", "8"))) as pool:
        for nombre, error in pool.map(correr, enumerate(elegidas * veces)):
            fallas += error is not None
            print(f"{'ok   ' if error is None else 'FALLA'} {nombre}" + (f"\n        {error}" if error is not None else ""), flush=True)
    total = len(elegidas) * veces
    print(f"\n{total - fallas} de {total} pruebas bien")
    sys.exit(1 if fallas else 0)


if __name__ == "__main__":
    main()
