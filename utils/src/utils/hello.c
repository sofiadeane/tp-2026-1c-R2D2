#include <utils/hello.h>

void saludar(char* quien) {
    printf("Hola desde %s!!\n", quien);
}
char* puerto;

int iniciar_servidor_kernel(char* puerto) {
    int socket_servidor;
    struct addrinfo hints, *servinfo;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    // char puerto_str[6];
    // sprintf(puerto_str, "%d", puerto);

    if (getaddrinfo(NULL, puerto, &hints, &servinfo) != 0) {
        perror("Error en getaddrinfo");
        return -1;
    }

    socket_servidor = socket(servinfo->ai_family, 
                             servinfo->ai_socktype,
                             servinfo->ai_protocol);

    if (socket_servidor < 0) {
        perror("Error al crear socket");
        freeaddrinfo(servinfo);
        return -1;
    }

    int activado = 1;
    setsockopt(socket_servidor, SOL_SOCKET, SO_REUSEADDR, &activado, sizeof(activado));

    if (bind(socket_servidor, servinfo->ai_addr, servinfo->ai_addrlen) != 0) {
        perror("Error en bind");
        close(socket_servidor);
        freeaddrinfo(servinfo);
        return -1;
    }

    if (listen(socket_servidor, SOMAXCONN) != 0) {
        perror("Error en listen");
        close(socket_servidor);
        freeaddrinfo(servinfo);
        return -1;
    }

    freeaddrinfo(servinfo);
    return socket_servidor;
}