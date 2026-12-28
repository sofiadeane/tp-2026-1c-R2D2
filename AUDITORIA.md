# Auditoría

Revisión del TP después de la entrega: seguridad, concurrencia, principios SOLID y patrones
de diseño. Las líneas citadas son del código **original** (commit `cf1634b`).

## Resultado

| | Original | Corregido |
|---|---|---|
| Pruebas de punta a punta | 11 de 31 | 31 de 31 |
| Warnings con `-Wall` | 4 | 0 (tampoco con `-Wextra`) |
| Errores de memoria (ASan + UBSan) | desbordes de heap y de stack, división por cero | ninguno |
| Carreras de datos (ThreadSanitizer) | varias | ninguna |

Los sanitizers solo ven el código que las pruebas ejecutan: "ninguno" quiere decir que no
apareció ninguno en 124 ejecuciones (las 31 pruebas, 4 veces), no que sea imposible.
También se corrieron los scripts de la cátedra: ningún módulo se cayó.

Las pruebas se escribieron durante la auditoría, muchas para reproducir un error ya
encontrado. Por eso el original falla tantas: el número mide los errores buscados, no la
calidad general de la entrega.

## Vulnerabilidades

Los módulos escuchan en todas las interfaces de red y no piden autenticación, así que
cualquiera que llegue al puerto puede mandarles datos. **Reproducido** significa que se
provocó la falla en el original; el resto se encontró leyendo.

| Problema | Dónde | Consecuencia | Estado |
|---|---|---|---|
| Lectura y escritura fuera de rango ([CWE-125], [CWE-787]) | `memory_stick/src/main.c:123` | Se leía memoria ajena del proceso o se lo tiraba. Reproducido | Corregido |
| Desborde de stack con el nombre de una IO ([CWE-121]) | `kernel_scheduler/src/main.c:766` | Caída del kernel. Reproducido | Corregido |
| Desborde de heap con la IP de un memory stick ([CWE-122]) | `kernel_memory/src/main.c:832` | Caída de la memoria. Reproducido | Corregido |
| Los mismos desbordes en los clientes | `cpu/src/main.c:184`, `io/src/main.c:102` | Caída del módulo | Corregido |
| Paquetes sin validar | `utils/src/utils/utils.c:192` | Un paquete vacío o con largo negativo tiraba al que lo recibía. Reproducido | Corregido |
| Overflow al controlar el límite de un segmento ([CWE-190]) | `cpu/src/main.c:87`, `kernel_memory/src/main.c:167` | Un proceso accedía a memoria de otro. Reproducido | Corregido |
| Path traversal en `INIT_PROC` ([CWE-22]) | `kernel_memory/src/main.c:987` | `../../archivo` leía cualquier archivo. Reproducido | Corregido |
| Prioridad negativa usada como índice ([CWE-129]) | `kernel_scheduler/src/main.c:276` | Escritura fuera del arreglo de colas. Reproducido | Corregido |
| Un cliente mudo bloqueaba a los demás ([CWE-400]) | los tres servidores | Nadie más podía conectarse. Reproducido | Corregido |
| Archivo de SWAP legible por otros y que seguía enlaces simbólicos | `swap/src/main.c` | Fuga o pisado de datos | Corregido |
| Sin autenticación ni cifrado entre módulos | todos | Quien llegue al puerto puede hacerse pasar por un módulo | **Pendiente** |

Lo pendiente es una limitación del diseño del TP: está pensado para una red de
confianza y no conviene exponerlo a Internet. `CLAVE=MensajeSuperSecreto`, en las configs de
`memory_stick`, no es una credencial: es un ejemplo que ningún módulo lee.

## Errores de concurrencia y de lógica

**Kernel Scheduler.** El estado estaba repartido en más de diez mutex. Un cambio de estado
toca varias estructuras a la vez, y otro hilo podía verlo por la mitad:

- Con el mutex simulado ocupado y dos CPUs, la CPU se liberaba *antes* de recibir la
  respuesta, y esta la leía el proceso siguiente. El sistema se colgaba siempre.
- Las respuestas de suspender y des-suspender compartían semáforo y se podían cruzar.
- Un `t_pcb` se liberaba mientras otro hilo lo seguía usando.
- Si se caía una CPU o una IO, sus procesos quedaban bloqueados para siempre. Lo mismo
  pasaba con los mutex de un proceso que terminaba sin soltarlos.
- Un mutex inexistente dejaba perdida a la CPU.
- El BSOD no terminaba nunca si había un proceso en `SUSP_READY`.

Era más seguro reescribir la sincronización que emparchar cada caso: ahora hay **un solo
mutex** para todo el estado, con una regla (nunca se espera a Kernel Memory teniéndolo tomado).

**Kernel Memory.** Las listas de procesos y huecos se usaban desde varios hilos sin un mutex
común. Además: uso de memoria ya liberada al eliminar un segmento, ciclo infinito o división
por cero al suspender sin SWAP conectado, y segmentos con id repetido.

**CPU.** Avisaba la syscall antes de guardar el contexto (otra CPU podía retomar el proceso
con registros viejos), perdía interrupciones que llegaban apenas se despachaba un proceso, no
validaba los operandos y no se enteraba de los memory sticks conectados después de arrancar.

## SOLID

SOLID nació para objetos. En C se aplica a módulos y funciones.

| Principio | En el original | Ahora |
|---|---|---|
| **S**, responsabilidad única | `main.c` de más de 1.400 líneas en los dos kernels. `utils` traía un servidor de prueba | Funciones cortas agrupadas por tema y sin el servidor de prueba. **Pendiente:** los dos kernels siguen siendo un solo archivo |
| **O**, abierto/cerrado | Agregar una instrucción o syscall era sumar un `else if` a una cadena de `strcmp` | Tablas: una fila por syscall y por instrucción, con sus parámetros. **Pendiente:** los algoritmos de planificación y de asignación se siguen eligiendo por nombre |
| **L**, sustitución | No aplica: no hay jerarquías de tipos | |
| **I**, interfaces chicas | Incluir `utils` obligaba a cada módulo a definir variables de CPU que no usaba | `utils` solo tiene conexiones y paquetes |
| **D**, inversión de dependencias | La lógica usa sockets y variables globales de forma directa | **Pendiente:** por eso las pruebas son de punta a punta y no unitarias |

## Patrones

**Presentes**

- **Productor–consumidor:** colas de READY y de cada IO.
- **Mediator:** Kernel Scheduler intermedia entre IO y Kernel Memory, que no se conocen.
- **Monitor:** el estado del planificador, un mutex y una variable de condición *(nuevo)*.
- **Despacho por tabla**, pariente de Command: syscalls e instrucciones *(nuevo)*.
- **Un hilo por conexión**, en todos los servidores.
- **Observer**, en su idea: Kernel Memory avisa cuando hay memoria nueva o se perdió un stick.

**Ausentes o violados**

- **Strategy:** FIFO, RR, Best Fit y Worst Fit son el caso de manual, y están resueltos con
  comparaciones de texto.
- **State:** las transiciones de un proceso no se validan. Un cambio inválido, como pasar de
  `EXIT` a `READY`, no lo frena nadie.
- **Encapsulamiento:** cualquier función puede modificar las estructuras globales.
- **DRY:** la búsqueda de un proceso por PID estaba copiada unas diez veces, y el intercambio
  de bloques con SWAP también se repetía *(corregido)*.

## Cambios de comportamiento

- Hay motivos de finalización nuevos: `CPU_DESCONECTADA`, `IO_DESCONECTADA`,
  `IO_NO_CONECTADA`, `MUTEX_INEXISTENTE`, `SCRIPT_INVALIDO`, `INSTRUCCION_INVALIDA`,
  `PARAMETRO_INVALIDO`, `MEMORIA_INACCESIBLE` y `SIN_CONTEXTO`.
- En FIFO y RR la prioridad se ignora. Antes, cualquiera mayor a 0 finalizaba el proceso.
- Un `STDIN` o `STDOUT` sobre una dirección inválida finaliza con `SEG_FAULT`.
- Una CPU recibe procesos recién cuando conectó su canal de interrupciones.
- El protocolo entre módulos cambió: no se pueden mezclar binarios nuevos y viejos.
- `SCRIPTS_BASEPATH` es relativo a `kernel_memory/`, en lugar de la ruta de una máquina.

## Qué sigue

1. Separar los dos kernels en archivos por tema (planificación, mutex, IO, segmentos, SWAP).
2. Strategy para los algoritmos y una tabla de transiciones válidas de proceso.
3. Con eso, pruebas unitarias que no necesiten levantar todo el sistema.

[CWE-22]: https://cwe.mitre.org/data/definitions/22.html
[CWE-121]: https://cwe.mitre.org/data/definitions/121.html
[CWE-122]: https://cwe.mitre.org/data/definitions/122.html
[CWE-125]: https://cwe.mitre.org/data/definitions/125.html
[CWE-129]: https://cwe.mitre.org/data/definitions/129.html
[CWE-190]: https://cwe.mitre.org/data/definitions/190.html
[CWE-400]: https://cwe.mitre.org/data/definitions/400.html
[CWE-787]: https://cwe.mitre.org/data/definitions/787.html
