#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Limites de almacenamiento utilizados por el analizador. */
#define MAX_NOMBRE          512
#define MAX_LINEA           8192
#define MAX_DIAGNOSTICOS    2000
#define MAX_CATEGORIA       48
#define MAX_DESCRIPCION     512
#define MAX_MENSAJE_GCC     1024
#define MAX_RUTA_GCC        512

/* Representa la severidad de un diagnostico. */
typedef enum {
    SEVERIDAD_ERROR,
    SEVERIDAD_ADVERTENCIA
} Severidad;

/* Almacena la ubicacion y descripcion de una observacion. */
typedef struct {
    int linea;
    int columna;
    Severidad severidad;
    char categoria[MAX_CATEGORIA];
    char descripcion[MAX_DESCRIPCION];
} Diagnostico;

/* Conserva la ubicacion de un delimitador que aun no se ha cerrado. */
typedef struct {
    char simbolo;
    int linea;
    int columna;
} Delimitador;

/* Estado general del analisis propio. */
static Diagnostico diagnosticos[MAX_DIAGNOSTICOS];
static size_t total_diagnosticos = 0;

static Delimitador pila_delimitadores[MAX_LINEA];
static int cima_pila = -1;

static int comentario_bloque_abierto = 0;
static int linea_inicio_comentario = 0;
static int columna_inicio_comentario = 0;

/* --------------------------------------------------------------------------
 * REGISTRO DE DIAGNOSTICOS
 * -------------------------------------------------------------------------- */

static void registrar_diagnostico(
    Severidad severidad,
    int linea,
    int columna,
    const char *categoria,
    const char *descripcion)
{
    Diagnostico *nuevo;

    if (total_diagnosticos >= MAX_DIAGNOSTICOS) {
        return;
    }

    nuevo = &diagnosticos[total_diagnosticos];

    nuevo->linea = linea;
    nuevo->columna = columna;
    nuevo->severidad = severidad;

    snprintf(nuevo->categoria, sizeof nuevo->categoria, "%s", categoria);
    snprintf(nuevo->descripcion, sizeof nuevo->descripcion, "%s", descripcion);

    total_diagnosticos++;
}

/* --------------------------------------------------------------------------
 * RECONOCIMIENTO DE CARACTERES E IDENTIFICADORES
 * -------------------------------------------------------------------------- */

static int es_inicio_identificador(char caracter)
{
    return isalpha((unsigned char)caracter) || caracter == '_';
}

static int es_parte_identificador(char caracter)
{
    return isalnum((unsigned char)caracter) || caracter == '_';
}

/* Reconoce las palabras reservadas de C11. */
static int es_palabra_reservada(const char *palabra)
{
    static const char *const palabras[] = {
        "auto", "break", "case", "char", "const", "continue",
        "default", "do", "double", "else", "enum", "extern",
        "float", "for", "goto", "if", "inline", "int", "long",
        "register", "restrict", "return", "short", "signed",
        "sizeof", "static", "struct", "switch", "typedef", "union",
        "unsigned", "void", "volatile", "while", "_Alignas",
        "_Alignof", "_Atomic", "_Bool", "_Complex", "_Generic",
        "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
        NULL
    };

    size_t indice;

    for (indice = 0; palabras[indice] != NULL; indice++) {
        if (strcmp(palabra, palabras[indice]) == 0) {
            return 1;
        }
    }

    return 0;
}

/* --------------------------------------------------------------------------
 * ANALISIS DE DELIMITADORES
 * -------------------------------------------------------------------------- */

static void apilar_delimitador(char simbolo, int linea, int columna)
{
    if (cima_pila + 1 >= MAX_LINEA) {
        registrar_diagnostico(
            SEVERIDAD_ERROR, linea, columna, "LIMITE",
            "Se excedio la capacidad de anidamiento de delimitadores.");
        return;
    }

    cima_pila++;
    pila_delimitadores[cima_pila].simbolo = simbolo;
    pila_delimitadores[cima_pila].linea = linea;
    pila_delimitadores[cima_pila].columna = columna;
}

static void cerrar_delimitador(char simbolo, int linea, int columna)
{
    char esperado;
    char mensaje[MAX_DESCRIPCION];

    if (cima_pila < 0) {
        snprintf(
            mensaje, sizeof mensaje,
            "El simbolo '%c' no tiene una apertura correspondiente.",
            simbolo);

        registrar_diagnostico(
            SEVERIDAD_ERROR, linea, columna, "SINTACTICO", mensaje);
        return;
    }

    esperado = (simbolo == ')') ? '(' :
               (simbolo == ']') ? '[' : '{';

    if (pila_delimitadores[cima_pila].simbolo != esperado) {
        snprintf(
            mensaje, sizeof mensaje,
            "Se encontro '%c', pero se esperaba el cierre de '%c' "
            "abierto en la linea %d, columna %d.",
            simbolo,
            pila_delimitadores[cima_pila].simbolo,
            pila_delimitadores[cima_pila].linea,
            pila_delimitadores[cima_pila].columna);

        registrar_diagnostico(
            SEVERIDAD_ERROR, linea, columna, "SINTACTICO", mensaje);
        return;
    }

    cima_pila--;
}

/* --------------------------------------------------------------------------
 * ANALISIS LEXICO BASICO
 * -------------------------------------------------------------------------- */

static void analizar_linea(const char *texto, int numero_linea)
{
    size_t posicion = 0;
    size_t longitud = strlen(texto);

    while (posicion < longitud) {
        char actual = texto[posicion];
        int columna = (int)posicion + 1;

        if (comentario_bloque_abierto) {
            if (posicion + 1 < longitud &&
                texto[posicion] == '*' &&
                texto[posicion + 1] == '/') {
                comentario_bloque_abierto = 0;
                posicion += 2;
            } else {
                posicion++;
            }
            continue;
        }

        if (posicion + 1 < longitud &&
            texto[posicion] == '/' &&
            texto[posicion + 1] == '/') {
            break;
        }

        if (posicion + 1 < longitud &&
            texto[posicion] == '/' &&
            texto[posicion + 1] == '*') {
            comentario_bloque_abierto = 1;
            linea_inicio_comentario = numero_linea;
            columna_inicio_comentario = columna;
            posicion += 2;
            continue;
        }

        if (actual == '"' || actual == '\'') {
            char comilla = actual;
            int cerrado = 0;

            posicion++;

            while (posicion < longitud) {
                if (texto[posicion] == '\\') {
                    posicion += (posicion + 1 < longitud) ? 2 : 1;
                } else if (texto[posicion] == comilla) {
                    posicion++;
                    cerrado = 1;
                    break;
                } else if (texto[posicion] == '\n' ||
                           texto[posicion] == '\r') {
                    break;
                } else {
                    posicion++;
                }
            }

            if (!cerrado) {
                registrar_diagnostico(
                    SEVERIDAD_ERROR,
                    numero_linea,
                    columna,
                    "LEXICO",
                    comilla == '"'
                        ? "La cadena de texto no se cerro antes del fin de linea."
                        : "El literal de caracter no se cerro correctamente.");
            }

            continue;
        }

        if (es_inicio_identificador(actual)) {
            char palabra[256];
            size_t indice = 0;

            while (posicion < longitud &&
                   es_parte_identificador(texto[posicion])) {
                if (indice + 1 < sizeof palabra) {
                    palabra[indice++] = texto[posicion];
                }
                posicion++;
            }

            palabra[indice] = '\0';
            (void)es_palabra_reservada(palabra);
            continue;
        }

        if (actual == '(' || actual == '[' || actual == '{') {
            apilar_delimitador(actual, numero_linea, columna);
        } else if (actual == ')' || actual == ']' || actual == '}') {
            cerrar_delimitador(actual, numero_linea, columna);
        } else if (!(isspace((unsigned char)actual) ||
                     isdigit((unsigned char)actual) ||
                     strchr("+-*/%=<>!&|^~?:.,;#\\", actual) != NULL)) {
            char mensaje[128];

            snprintf(
                mensaje, sizeof mensaje,
                "El caracter '%c' no esta contemplado por el analizador propio.",
                actual);

            registrar_diagnostico(
                SEVERIDAD_ADVERTENCIA,
                numero_linea,
                columna,
                "CARACTER",
                mensaje);
        }

        posicion++;
    }
}

/* Registra estructuras que permanecieron abiertas al finalizar el archivo. */
static void finalizar_analisis_lexico(void)
{
    char mensaje[MAX_DESCRIPCION];

    if (comentario_bloque_abierto) {
        snprintf(
            mensaje, sizeof mensaje,
            "El comentario iniciado en la linea %d, columna %d, no fue cerrado.",
            linea_inicio_comentario,
            columna_inicio_comentario);

        registrar_diagnostico(
            SEVERIDAD_ERROR,
            linea_inicio_comentario,
            columna_inicio_comentario,
            "LEXICO",
            mensaje);
    }

    while (cima_pila >= 0) {
        snprintf(
            mensaje, sizeof mensaje,
            "El delimitador '%c' abierto en la linea %d, columna %d, "
            "no tiene un cierre correspondiente.",
            pila_delimitadores[cima_pila].simbolo,
            pila_delimitadores[cima_pila].linea,
            pila_delimitadores[cima_pila].columna);

        registrar_diagnostico(
            SEVERIDAD_ERROR,
            pila_delimitadores[cima_pila].linea,
            pila_delimitadores[cima_pila].columna,
            "SINTACTICO",
            mensaje);

        cima_pila--;
    }
}

/* --------------------------------------------------------------------------
 * CONTROL DE LINEAS LARGAS
 * -------------------------------------------------------------------------- */

static int descartar_resto_linea(FILE *archivo, int primer_caracter)
{
    int caracter = primer_caracter;

    while (caracter != '\n' && caracter != EOF) {
        caracter = fgetc(archivo);
    }

    return 1;
}

static int comprobar_longitud_linea(
    FILE *archivo,
    const char *texto,
    int numero_linea)
{
    size_t longitud = strlen(texto);
    int siguiente;

    if (longitud == 0 || texto[longitud - 1] == '\n') {
        return 0;
    }

    siguiente = fgetc(archivo);

    if (siguiente == EOF) {
        return 0;
    }

    if (siguiente == '\n') {
        return 0;
    }

    if (siguiente == '\r') {
        int despues = fgetc(archivo);

        if (despues == '\n' || despues == EOF) {
            return 0;
        }

        descartar_resto_linea(archivo, despues);
    } else {
        descartar_resto_linea(archivo, siguiente);
    }

    registrar_diagnostico(
        SEVERIDAD_ERROR,
        numero_linea,
        MAX_LINEA,
        "LECTURA",
        "La linea supera la capacidad maxima de lectura. "
        "No se analizo su contenido para evitar resultados incompletos.");

    return 1;
}

/* --------------------------------------------------------------------------
 * VALIDACION DE ARCHIVOS VACIOS Y ERRORES DE LECTURA
 * -------------------------------------------------------------------------- */

/*
 * Comprueba si el archivo contiene informacion.
 *
 * Retorna:
 *  1: el archivo contiene informacion.
 *  0: el archivo esta vacio.
 * -1: ocurrio un error durante la comprobacion.
 */
static int comprobar_archivo_vacio(FILE *archivo)
{
    int caracter;

    caracter = fgetc(archivo);

    if (caracter == EOF) {
        if (ferror(archivo)) {
            return -1;
        }

        return 0;
    }

    if (ungetc(caracter, archivo) == EOF) {
        return -1;
    }

    return 1;
}

/* Comprueba si el flujo presenta un error de lectura. */
static int comprobar_error_lectura(FILE *archivo)
{
    if (ferror(archivo)) {
        return 1;
    }

    return 0;
}

/* --------------------------------------------------------------------------
 * NUEVA FUNCIONALIDAD: VALIDACION DEL NOMBRE DE ARCHIVO
 * -------------------------------------------------------------------------- */

/*
 * Lee el nombre del archivo y comprueba que no supere la capacidad
 * disponible en el arreglo.
 *
 * Retorna:
 *  1: nombre leido correctamente.
 *  0: no se pudo leer la entrada.
 * -1: el nombre introducido supera la capacidad permitida.
 */
static int leer_nombre_archivo(char *nombre, size_t capacidad)
{
    size_t longitud;
    int caracter;

    if (fgets(nombre, capacidad, stdin) == NULL) {
        return 0;
    }

    longitud = strlen(nombre);

    if (longitud > 0 && nombre[longitud - 1] == '\n') {
        nombre[longitud - 1] = '\0';
        return 1;
    }

    if (longitud > 0 && nombre[longitud - 1] == '\r') {
        nombre[longitud - 1] = '\0';
        caracter = getchar();

        if (caracter == '\n' || caracter == EOF) {
            return 1;
        }
    } else {
        caracter = getchar();

        if (caracter == '\n' || caracter == EOF) {
            return 1;
        }
    }

    while (caracter != '\n' && caracter != EOF) {
        caracter = getchar();
    }

    nombre[0] = '\0';
    return -1;
}

/* --------------------------------------------------------------------------
 * PRESENTACION DE RESULTADOS
 * -------------------------------------------------------------------------- */

static void mostrar_resultados_propios(void)
{
    size_t indice;
    int errores = 0;
    int advertencias = 0;

    printf("\n============================================================\n");
    printf("             RESULTADOS DEL ANALISIS PROPIO\n");
    printf("============================================================\n");

    for (indice = 0; indice < total_diagnosticos; indice++) {
        const Diagnostico *actual = &diagnosticos[indice];

        printf("\n[%s] %s\n",
               actual->severidad == SEVERIDAD_ERROR
                   ? "ERROR" : "ADVERTENCIA",
               actual->categoria);

        printf("  Ubicacion    : linea %d, columna %d\n",
               actual->linea, actual->columna);
        printf("  Descripcion  : %s\n", actual->descripcion);

        if (actual->severidad == SEVERIDAD_ERROR) {
            errores++;
        } else {
            advertencias++;
        }
    }

    if (total_diagnosticos == 0) {
        printf("No se encontraron observaciones en las comprobaciones propias.\n");
    }

    printf("\nResumen del analisis propio:\n");
    printf("  Errores      : %d\n", errores);
    printf("  Advertencias : %d\n", advertencias);
}

/* Presenta una explicacion orientativa para diagnosticos frecuentes de GCC. */
static void explicar_diagnostico_gcc(const char *mensaje)
{
    if (strstr(mensaje, "undeclared") != NULL ||
        strstr(mensaje, "was not declared") != NULL) {
        printf("  Orientacion  : Comprueba si el identificador fue declarado "
               "y si esta escrito correctamente.\n");
    } else if (strstr(mensaje, "unused variable") != NULL) {
        printf("  Orientacion  : La variable fue declarada, pero no se utiliza. "
               "Usala o elimina su declaracion si no es necesaria.\n");
    } else if (strstr(mensaje, "redefinition") != NULL) {
        printf("  Orientacion  : Revisa si declaraste mas de una vez el mismo "
               "identificador dentro del mismo ambito.\n");
    } else if (strstr(mensaje, "conflicting types") != NULL) {
        printf("  Orientacion  : Verifica que las declaraciones de la funcion "
               "o variable utilicen tipos compatibles.\n");
    } else if (strstr(mensaje, "format") != NULL) {
        printf("  Orientacion  : Compara los especificadores de formato de "
               "printf/scanf con los tipos de datos utilizados.\n");
    } else if (strstr(mensaje, "implicit declaration") != NULL) {
        printf("  Orientacion  : Incluye la cabecera correspondiente o declara "
               "la funcion antes de llamarla.\n");
    } else if (strstr(mensaje, "expected") != NULL) {
        printf("  Orientacion  : Revisa los simbolos y la estructura de la "
               "instruccion cerca de la ubicacion indicada.\n");
    } else {
        printf("  Orientacion  : Consulta el mensaje original de GCC y revisa "
               "el codigo de esa linea y las cercanas.\n");
    }
}

/* --------------------------------------------------------------------------
 * INTEGRACION CON GCC
 * -------------------------------------------------------------------------- */

static int agregar_nombre_entre_comillas(
    char *destino,
    size_t capacidad,
    size_t *usados,
    const char *nombre)
{
    const char *caracter;

    for (caracter = nombre; *caracter != '\0'; caracter++) {
        if (*caracter == '\'') {
            const char escape[] = "'\\''";
            size_t longitud = sizeof escape - 1;

            if (*usados + longitud >= capacidad) {
                return 0;
            }

            memcpy(destino + *usados, escape, longitud);
            *usados += longitud;
        } else {
            if (*usados + 1 >= capacidad) {
                return 0;
            }

            destino[(*usados)++] = *caracter;
        }
    }

    return 1;
}

/* Ejecuta GCC en modo de comprobacion sin generar un archivo ejecutable. */
static int revisar_con_gcc(
    const char *nombre,
    int *errores_gcc,
    int *advertencias_gcc)
{
    char comando[MAX_NOMBRE * 4 + 1024];
    char archivo_log[MAX_RUTA_GCC];
    char linea_salida[2048];
    size_t usados;
    FILE *log;
    int estado;
    int total_notas = 0;

    *errores_gcc = 0;
    *advertencias_gcc = 0;

    snprintf(
        archivo_log, sizeof archivo_log,
        "/tmp/analizador_gcc_%ld.log", (long)getpid());

    usados = (size_t)snprintf(
        comando, sizeof comando,
        "gcc -std=c11 -Wall -Wextra -Wpedantic "
        "-fsyntax-only -fdiagnostics-color=never "
        "-fno-diagnostics-show-caret ");

    if (usados >= sizeof comando ||
        !agregar_nombre_entre_comillas(
            comando, sizeof comando, &usados, nombre)) {
        fprintf(stderr, "Error: el nombre del archivo es demasiado largo.\n");
        return -1;
    }

    if (usados + strlen(" 2> ") + strlen(archivo_log) + 1 >=
        sizeof comando) {
        fprintf(stderr, "Error: no hay espacio para construir el comando GCC.\n");
        return -1;
    }

    snprintf(
        comando + usados, sizeof comando - usados,
        " 2> %s", archivo_log);

    printf("\n============================================================\n");
    printf("                 REVISION CON GCC\n");
    printf("============================================================\n");

    fflush(stdout);
    estado = system(comando);

    if (estado == -1) {
        fprintf(stderr, "No fue posible iniciar el proceso de GCC.\n");
        remove(archivo_log);
        return -1;
    }

    log = fopen(archivo_log, "r");

    if (log == NULL) {
        fprintf(stderr, "No fue posible abrir el registro de diagnosticos de GCC.\n");
        remove(archivo_log);
        return -1;
    }

    while (fgets(linea_salida, sizeof linea_salida, log) != NULL) {
        char archivo_diag[MAX_RUTA_GCC];
        char tipo[32];
        char mensaje[MAX_MENSAJE_GCC];
        int linea = 0;
        int columna = 0;
        char *fin;

        if (sscanf(
                linea_salida,
                "%511[^:]:%d:%d: %31[^:]: %1023[^\n]",
                archivo_diag, &linea, &columna, tipo, mensaje) == 5) {

            fin = mensaje + strlen(mensaje);

            while (fin > mensaje &&
                   (fin[-1] == '\r' || fin[-1] == '\n')) {
                *--fin = '\0';
            }

            if (strcmp(tipo, "note") == 0) {
                printf("  Nota de GCC  : %s\n", mensaje);
                total_notas++;
                continue;
            }

            printf("\n[%s DEL COMPILADOR]\n",
                   strcmp(tipo, "warning") == 0
                       ? "ADVERTENCIA" : "ERROR");

            printf("  Archivo      : %s\n", archivo_diag);
            printf("  Ubicacion    : linea %d, columna %d\n", linea, columna);
            printf("  Mensaje GCC  : %s\n", mensaje);

            explicar_diagnostico_gcc(mensaje);

            if (strcmp(tipo, "warning") == 0) {
                (*advertencias_gcc)++;
            } else if (strcmp(tipo, "error") == 0 ||
                       strcmp(tipo, "fatal error") == 0) {
                (*errores_gcc)++;
            }
        } else {
            printf("%s", linea_salida);
        }
    }

    if (ferror(log)) {
        fprintf(stderr, "Error al leer el registro de diagnosticos de GCC.\n");
        fclose(log);
        remove(archivo_log);
        return -1;
    }

    fclose(log);
    remove(archivo_log);

    printf("\nResumen de GCC:\n");
    printf("  Errores      : %d\n", *errores_gcc);
    printf("  Advertencias : %d\n", *advertencias_gcc);

    if (*errores_gcc == 0 && *advertencias_gcc == 0 && total_notas == 0 &&
        WIFEXITED(estado) && WEXITSTATUS(estado) == 0) {
        printf("  Estado       : sin errores ni advertencias.\n");
    }

    if (!WIFEXITED(estado)) {
        return -1;
    }

    return WEXITSTATUS(estado);
}

/* --------------------------------------------------------------------------
 * RESUMEN GENERAL
 * -------------------------------------------------------------------------- */

static int mostrar_resumen_final(
    int errores_gcc,
    int advertencias_gcc,
    int resultado_gcc)
{
    size_t indice;
    int errores_propios = 0;
    int advertencias_propias = 0;
    int errores_totales;
    int advertencias_totales;

    for (indice = 0; indice < total_diagnosticos; indice++) {
        if (diagnosticos[indice].severidad == SEVERIDAD_ERROR) {
            errores_propios++;
        } else {
            advertencias_propias++;
        }
    }

    errores_totales = errores_propios + errores_gcc;
    advertencias_totales = advertencias_propias + advertencias_gcc;

    printf("\n============================================================\n");
    printf("                    RESUMEN FINAL\n");
    printf("============================================================\n");
    printf("Errores del analizador propio : %d\n", errores_propios);
    printf("Errores de GCC                : %d\n", errores_gcc);
    printf("Advertencias propias          : %d\n", advertencias_propias);
    printf("Advertencias de GCC           : %d\n", advertencias_gcc);
    printf("------------------------------------------------------------\n");
    printf("TOTAL DE ERRORES              : %d\n", errores_totales);
    printf("TOTAL DE ADVERTENCIAS         : %d\n", advertencias_totales);

    if (resultado_gcc == -1) {
        printf("\nESTADO: NO SE PUDO COMPLETAR LA REVISION CON GCC.\n");
        return EXIT_FAILURE;
    }

    if (errores_totales > 0 || resultado_gcc != 0) {
        printf("\nESTADO: SE DETECTARON ERRORES. ES NECESARIO REVISAR EL CODIGO.\n");
        return EXIT_FAILURE;
    }

    if (advertencias_totales > 0) {
        printf("\nESTADO: ANALISIS COMPLETADO CON ADVERTENCIAS.\n");
        return EXIT_SUCCESS;
    }

    printf("\nESTADO: ANALISIS COMPLETADO SIN ERRORES NI ADVERTENCIAS.\n");
    return EXIT_SUCCESS;
}

/* --------------------------------------------------------------------------
 * VALIDACION DEL ARCHIVO DE ENTRADA
 * -------------------------------------------------------------------------- */

static int validar_extension_c(const char *nombre)
{
    const char *punto;
    const char *separador;

    punto = strrchr(nombre, '.');
    separador = strrchr(nombre, '/');

    if (punto == NULL) {
        return 0;
    }

    if (separador != NULL && punto < separador) {
        return 0;
    }

    if (punto[1] == '\0' || punto[2] != '\0') {
        return 0;
    }

    return tolower((unsigned char)punto[1]) == 'c';
}

/* --------------------------------------------------------------------------
 * FUNCION PRINCIPAL
 * -------------------------------------------------------------------------- */

int main(void)
{
    FILE *archivo;
    char nombre[MAX_NOMBRE];
    char texto[MAX_LINEA];

    int numero_linea = 0;
    int errores_gcc = 0;
    int advertencias_gcc = 0;
    int resultado_gcc;
    int resultado_final;
    int estado_archivo;
    int estado_nombre;

    printf("============================================================\n");
    printf("              ANALIZADOR DE CODIGO FUENTE C\n");
    printf("============================================================\n");
    printf("Introduce el nombre del archivo .c que deseas analizar: ");

    /*
     * NUEVO: lee el nombre y comprueba que no exceda el buffer.
     */
    estado_nombre = leer_nombre_archivo(nombre, sizeof nombre);

    if (estado_nombre == 0) {
        fprintf(stderr, "\nError: no se pudo leer el nombre del archivo.\n");
        return EXIT_FAILURE;
    }

    if (estado_nombre == -1) {
        fprintf(
            stderr,
            "\nError: el nombre o la ruta del archivo supera "
            "la capacidad maxima de %d caracteres.\n",
            MAX_NOMBRE - 1);
        return EXIT_FAILURE;
    }

    if (nombre[0] == '\0') {
        fprintf(stderr, "Error: debes introducir un nombre de archivo.\n");
        return EXIT_FAILURE;
    }

    if (!validar_extension_c(nombre)) {
        fprintf(
            stderr,
            "Error: el archivo '%s' no tiene una extension .c valida.\n",
            nombre);
        return EXIT_FAILURE;
    }

    archivo = fopen(nombre, "r");

    if (archivo == NULL) {
        fprintf(stderr, "Error: no se pudo abrir el archivo '%s'.\n", nombre);
        perror("Detalle");
        return EXIT_FAILURE;
    }

    /* Verifica que el archivo tenga contenido antes de analizarlo. */
    estado_archivo = comprobar_archivo_vacio(archivo);

    if (estado_archivo == -1) {
        fprintf(
            stderr,
            "Error: no se pudo comprobar el contenido del archivo '%s'.\n",
            nombre);
        perror("Detalle de lectura");
        fclose(archivo);
        return EXIT_FAILURE;
    }

    if (estado_archivo == 0) {
        fprintf(
            stderr,
            "\nError: el archivo '%s' esta vacio. "
            "No hay codigo fuente para analizar.\n",
            nombre);
        fclose(archivo);
        return EXIT_FAILURE;
    }

    printf("\nArchivo seleccionado: %s\n", nombre);
    printf("Iniciando comprobaciones lexicas y estructurales...\n");

    /* Lee cada linea y verifica que no exceda la capacidad del buffer. */
    while (fgets(texto, sizeof texto, archivo) != NULL) {
        numero_linea++;

        if (comprobar_longitud_linea(
                archivo, texto, numero_linea)) {

            if (comprobar_error_lectura(archivo)) {
                fprintf(
                    stderr,
                    "Error: ocurrio un problema al descartar una linea extensa.\n");
                fclose(archivo);
                return EXIT_FAILURE;
            }

            continue;
        }

        analizar_linea(texto, numero_linea);
    }

    /* Verifica si el ciclo termino por un error de lectura. */
    if (comprobar_error_lectura(archivo)) {
        fprintf(
            stderr,
            "Error: ocurrio un problema durante la lectura del archivo '%s'.\n",
            nombre);
        perror("Detalle de lectura");
        fclose(archivo);
        return EXIT_FAILURE;
    }

    if (fclose(archivo) != 0) {
        fprintf(
            stderr,
            "Error: no se pudo cerrar correctamente el archivo '%s'.\n",
            nombre);
        perror("Detalle de cierre");
        return EXIT_FAILURE;
    }

    finalizar_analisis_lexico();

    mostrar_resultados_propios();

    resultado_gcc = revisar_con_gcc(
        nombre, &errores_gcc, &advertencias_gcc);

    resultado_final = mostrar_resumen_final(
        errores_gcc, advertencias_gcc, resultado_gcc);

    return resultado_final;
}
