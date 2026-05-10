#include <utils/hello.h>
#include "cpu.h"

t_config* config;
t_log* logger;
t_log_level log_level;

char* ip_kscheduler;
char* puerto_kscheduler;
int socket_kscheduler;

char* ip_kmemory;
char* puerto_kmemory;
int socket_kmemory;

char* ip_memorystick;
char* puerto_memorystick;
int socket_memorystick;

int cpu_id;


int main(int argc, char* argv[]) {
   saludar("cpu");
   obtener_config();

   logger = log_create("cpu.log", "CPU", true, log_level);

    // ------------------------- Conexion a Kernel Scheduler -------------------------
   socket_kscheduler = crear_conexion(ip_kscheduler, puerto_kscheduler);
   if (socket_kscheduler == -1) {
       log_error(logger, "No se pudo conectar al kernel scheduler");
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al kernel scheduler");


   t_modulo mi_credencial = CPU;
   if (send(socket_kscheduler, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }
   if (send(socket_kscheduler, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }
   int confirmacion = 0;
   if (recv(socket_kscheduler, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con kernel scheduler");
   } else {
       log_error(logger, "Error en handshake con kernel scheduler");
       close(socket_kscheduler);
       return EXIT_FAILURE;
   }


    // ------------------------- Conexion a Kernel Memory -------------------------
   socket_kmemory = crear_conexion(ip_kmemory, puerto_kmemory);
   if (socket_kmemory == -1) {
       log_error(logger, "No se pudo conectar al kernel memory");
       close(socket_kscheduler);  // cierro el socket ya que se conectó exitosamente antes
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al kernel memory");


   if (send(socket_kmemory, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory); // cierro ambos sockets por el error de conexion
       return EXIT_FAILURE;
   }
   if (send(socket_kmemory, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }
   confirmacion = 0;
   if (recv(socket_kmemory, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con kernel memory");
   } else {
       log_error(logger, "Error en handshake con kernel memory");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }


    // ------------------------- Conexion a memory_stick -------------------------
   socket_memorystick = crear_conexion(ip_memorystick, puerto_memorystick);
   if (socket_memorystick == -1) {
       log_error(logger, "No se pudo conectar al memory stick");
       close(socket_kscheduler);
       close(socket_kmemory);
       return EXIT_FAILURE;
   }
   log_info(logger, "Conectado al memory stick");


   if (send(socket_memorystick, &mi_credencial, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar identificacion al memory stick");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_memorystick);
       return EXIT_FAILURE;
   }
   if (send(socket_memorystick, &cpu_id, sizeof(int), 0) == -1) {
       log_error(logger, "Error al enviar cpu_id al memory stick");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_memorystick);
       return EXIT_FAILURE;
   }
   confirmacion = 0;
   if (recv(socket_memorystick, &confirmacion, sizeof(int), 0) > 0 && confirmacion == 1) {
       log_info(logger, "Handshake exitoso con memory stick");
   } else {
       log_error(logger, "Error en handshake con memory stick");
       close(socket_kscheduler);
       close(socket_kmemory);
       close(socket_memorystick);
       return EXIT_FAILURE;
   }


   close(socket_kscheduler);
   close(socket_kmemory);
   close(socket_memorystick);
   log_destroy(logger);
   config_destroy(config);


   return EXIT_SUCCESS;
}


void obtener_config() {
   config = config_create("cpu.config");

   ip_kscheduler = config_get_string_value(config, "IP_KSCHEDULER");
   puerto_kscheduler = config_get_string_value(config, "PUERTO_KSCHEDULER");

   ip_kmemory = config_get_string_value(config, "IP_KMEMORY");
   puerto_kmemory = config_get_string_value(config, "PUERTO_KMEMORY");

   ip_memorystick = config_get_string_value(config, "IP_MEMORYSTICK");
   puerto_memorystick = config_get_string_value(config, "PUERTO_MEMORYSTICK");

   cpu_id = config_get_int_value(config, "CPU_ID");

   log_level = log_level_from_string(config_get_string_value(config, "LOG_LEVEL"));
}