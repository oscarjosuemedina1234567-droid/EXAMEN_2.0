#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_NOMBRE          512
#define MAX_LINEA           8192
#define MAX_DIAGNOSTICOS    2000
#define MAX_CATEGORIA       48
#define MAX_DESCRIPCION     512
#define MAX_PILA            8192

typedef enum {
    ERROR,
    ADVERTENCIA
} Severidad;

typedef struct {
    int linea;
    int columna;
    Severidad severidad;
    char categoria[MAX_CATEGORIA];
    char descripcion[MAX_DESCRIPCION];
} Diagnostico;

typedef struct {
    char simbolo;
    int linea;
    int columna;
} Delimitador;

static Diagnostico diagnosticos[MAX_DIAGNOSTICOS];
static int total_diagnosticos = 0;

static Delimitador pila[MAX_PILA];
static int cima = -1;

static int dentro_comentario_bloque = 0;
static int dentro_comentario_token = 0;

static long long total_tokens = 0;
static long long tokens_reservadas = 0;
static long long tokens_identificadores = 0;
static long long tokens_numeros = 0;
static long long tokens_cadenas = 0;
static long long tokens_caracteres = 0;
static long long tokens_operadores = 0;
static long long tokens_delimitadores = 0;
static long long tokens_separadores = 0;
static long long tokens_preprocesador = 0;
static long long tokens_desconocidos = 0;
static int gcc_correcto = 0;

static const char *palabras_reservadas[] = {
    "auto", "break", "case", "char", "const", "continue",
    "default", "do", "double", "else", "enum", "extern",
    "float", "for", "goto", "if", "inline", "int", "long",
    "register", "restrict", "return", "short", "signed",
    "sizeof", "static", "struct", "switch", "typedef",
    "union", "unsigned", "void", "volatile", "while",
    "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex",
    "_Generic", "_Imaginary", "_Noreturn", "_Static_assert",
    "_Thread_local"
};

static const char *operadores[] = {
    ">>=", "<<=", "...", "->", "++", "--", "&&", "||",
    "<=", ">=", "==", "!=", "+=", "-=", "*=", "/=",
    "%=", "&=", "|=", "^=", "<<", ">>"
};

static void registrar_diagnostico(
    int linea, int columna, Severidad severidad,
    const char *categoria, const char *descripcion
) {
    if (total_diagnosticos >= MAX_DIAGNOSTICOS) {
        return;
    }

    Diagnostico *d = &diagnosticos[total_diagnosticos++];
    d->linea = linea;
    d->columna = columna;
    d->severidad = severidad;
    snprintf(d->categoria, MAX_CATEGORIA, "%s", categoria);
    snprintf(d->descripcion, MAX_DESCRIPCION, "%s", descripcion);
}

static int es_linea_vacia(const char *texto) {
    while (*texto != '\0') {
        if (!isspace((unsigned char)*texto)) {
            return 0;
        }
        texto++;
    }
    return 1;
}

static int contar_caracteres_linea(const char *texto) {
    int contador = 0;
    while (texto[contador] != '\0' && texto[contador] != '\n') {
        contador++;
    }
    return contador;
}

static void contar_espacios_y_tabulaciones(
    const char *texto, long long *total_espacios, long long *total_tab
) {
    for (int i = 0; texto[i] != '\0'; i++) {
        if (texto[i] == ' ') {
            (*total_espacios)++;
        } else if (texto[i] == '\t') {
            (*total_tab)++;
        }
    }
}

static int analizar_comentarios(const char *texto, int *dentro_bloque) {
    int encontro_comentario = 0;
    int dentro_cadena = 0;
    int dentro_caracter = 0;
    int escape = 0;

    for (int i = 0; texto[i] != '\0'; i++) {
        char actual = texto[i];
        char siguiente = texto[i + 1];

        if (*dentro_bloque) {
            encontro_comentario = 1;
            if (actual == '*' && siguiente == '/') {
                *dentro_bloque = 0;
                i++;
            }
            continue;
        }

        if (escape) {
            escape = 0;
            continue;
        }

        if ((dentro_cadena || dentro_caracter) && actual == '\\') {
            escape = 1;
            continue;
        }

        if (!dentro_caracter && actual == '"') {
            dentro_cadena = !dentro_cadena;
            continue;
        }

        if (!dentro_cadena && actual == '\'') {
            dentro_caracter = !dentro_caracter;
            continue;
        }

        if (dentro_cadena || dentro_caracter) {
            continue;
        }

        if (actual == '/' && siguiente == '/') {
            encontro_comentario = 1;
            break;
        }

        if (actual == '/' && siguiente == '*') {
            encontro_comentario = 1;
            *dentro_bloque = 1;
            i++;
        }
    }
    return encontro_comentario;
}

static int es_palabra_reservada(const char *texto, int longitud) {
    size_t cantidad = sizeof(palabras_reservadas) /
                      sizeof(palabras_reservadas[0]);

    for (size_t i = 0; i < cantidad; i++) {
        if ((int)strlen(palabras_reservadas[i]) == longitud &&
            strncmp(texto, palabras_reservadas[i], (size_t)longitud) == 0) {
            return 1;
        }
    }
    return 0;
}

static void mostrar_token(
    const char *tipo, const char *texto, int longitud,
    int linea, int columna
) {
    printf("%-18s | %-24.*s | %5d | %5d\n",
           tipo, longitud, texto, linea, columna);
    total_tokens++;
}

static int longitud_operador(const char *texto) {
    size_t cantidad = sizeof(operadores) / sizeof(operadores[0]);

    for (size_t i = 0; i < cantidad; i++) {
        int longitud = (int)strlen(operadores[i]);
        if (strncmp(texto, operadores[i], (size_t)longitud) == 0) {
            return longitud;
        }
    }

    if (strchr("+-*/%=<>!&|^~?:", texto[0]) != NULL) {
        return 1;
    }
    return 0;
}

/* Tokeniza el contenido de cada linea y muestra tipo, texto y posicion. */
static void tokenizar_linea(const char *texto, int numero_linea) {
    int i = 0;

    while (texto[i] != '\0' && texto[i] != '\n') {
        int inicio = i;
        int longitud = 0;

        if (dentro_comentario_token) {
            if (texto[i] == '*' && texto[i + 1] == '/') {
                dentro_comentario_token = 0;
                i += 2;
            } else {
                i++;
            }
            continue;
        }

        if (isspace((unsigned char)texto[i])) {
            i++;
            continue;
        }

        if (texto[i] == '/' && texto[i + 1] == '/') {
            break;
        }

        if (texto[i] == '/' && texto[i + 1] == '*') {
            dentro_comentario_token = 1;
            i += 2;
            continue;
        }

        if (texto[i] == '#') {
            while (texto[i] != '\0' && texto[i] != '\n' &&
                   !isspace((unsigned char)texto[i])) {
                i++;
            }
            longitud = i - inicio;
            mostrar_token("PREPROCESADOR", texto + inicio, longitud,
                          numero_linea, inicio + 1);
            tokens_preprocesador++;
            continue;
        }

        if (isalpha((unsigned char)texto[i]) || texto[i] == '_') {
            i++;
            while (isalnum((unsigned char)texto[i]) || texto[i] == '_') {
                i++;
            }
            longitud = i - inicio;

            if (es_palabra_reservada(texto + inicio, longitud)) {
                mostrar_token("PALABRA RESERVADA", texto + inicio,
                              longitud, numero_linea, inicio + 1);
                tokens_reservadas++;
            } else {
                mostrar_token("IDENTIFICADOR", texto + inicio,
                              longitud, numero_linea, inicio + 1);
                tokens_identificadores++;
            }
            continue;
        }

        if (isdigit((unsigned char)texto[i]) ||
            (texto[i] == '.' && isdigit((unsigned char)texto[i + 1]))) {
            i++;
            while (isalnum((unsigned char)texto[i]) ||
                   texto[i] == '.' || texto[i] == '_') {
                i++;
            }
            if ((texto[i] == '+' || texto[i] == '-') && i > inicio &&
                (texto[i - 1] == 'e' || texto[i - 1] == 'E' ||
                 texto[i - 1] == 'p' || texto[i - 1] == 'P')) {
                i++;
                while (isalnum((unsigned char)texto[i]) ||
                       texto[i] == '.' || texto[i] == '_') {
                    i++;
                }
            }
            longitud = i - inicio;
            mostrar_token("NUMERO", texto + inicio, longitud,
                          numero_linea, inicio + 1);
            tokens_numeros++;
            continue;
        }

        if (texto[i] == '"') {
            i++;
            while (texto[i] != '\0' && texto[i] != '\n') {
                if (texto[i] == '\\' && texto[i + 1] != '\0') {
                    i += 2;
                } else if (texto[i] == '"') {
                    i++;
                    break;
                } else {
                    i++;
                }
            }
            longitud = i - inicio;
            mostrar_token("CADENA", texto + inicio, longitud,
                          numero_linea, inicio + 1);
            tokens_cadenas++;
            continue;
        }

        if (texto[i] == '\'') {
            i++;
            while (texto[i] != '\0' && texto[i] != '\n') {
                if (texto[i] == '\\' && texto[i + 1] != '\0') {
                    i += 2;
                } else if (texto[i] == '\'') {
                    i++;
                    break;
                } else {
                    i++;
                }
            }
            longitud = i - inicio;
            mostrar_token("CARACTER", texto + inicio, longitud,
                          numero_linea, inicio + 1);
            tokens_caracteres++;
            continue;
        }

        if (strchr("(){}[]", texto[i]) != NULL) {
            i++;
            mostrar_token("DELIMITADOR", texto + inicio, 1,
                          numero_linea, inicio + 1);
            tokens_delimitadores++;
            continue;
        }

        if (strchr(",;.", texto[i]) != NULL) {
            i++;
            mostrar_token("SEPARADOR", texto + inicio, 1,
                          numero_linea, inicio + 1);
            tokens_separadores++;
            continue;
        }

        longitud = longitud_operador(texto + i);
        if (longitud > 0) {
            i += longitud;
            mostrar_token("OPERADOR", texto + inicio, longitud,
                          numero_linea, inicio + 1);
            tokens_operadores++;
            continue;
        }

        i++;
        mostrar_token("TOKEN DESCONOCIDO", texto + inicio, 1,
                      numero_linea, inicio + 1);
        tokens_desconocidos++;
    }
}

static void mostrar_resumen_tokens(void) {
    printf("\n========== RESUMEN DE TOKENIZACION ============\n");
    printf("Total de tokens:             %lld\n", total_tokens);
    printf("Palabras reservadas:         %lld\n", tokens_reservadas);
    printf("Identificadores:             %lld\n", tokens_identificadores);
    printf("Numeros:                     %lld\n", tokens_numeros);
    printf("Cadenas:                     %lld\n", tokens_cadenas);
    printf("Caracteres:                  %lld\n", tokens_caracteres);
    printf("Operadores:                  %lld\n", tokens_operadores);
    printf("Delimitadores:               %lld\n", tokens_delimitadores);
    printf("Separadores:                 %lld\n", tokens_separadores);
    printf("Directivas de preprocesador: %lld\n", tokens_preprocesador);
    printf("Tokens desconocidos:         %lld\n", tokens_desconocidos);
}

static void apilar_delimitador(char simbolo, int linea, int columna) {
    if (cima >= MAX_PILA - 1) {
        registrar_diagnostico(linea, columna, ERROR, "Delimitadores",
                              "Se alcanzo el limite de delimitadores.");
        return;
    }

    cima++;
    pila[cima].simbolo = simbolo;
    pila[cima].linea = linea;
    pila[cima].columna = columna;
}

static void cerrar_delimitador(char simbolo, int linea, int columna) {
    char esperado;

    if (cima < 0) {
        registrar_diagnostico(linea, columna, ERROR, "Delimitadores",
                              "Se encontro un cierre sin apertura correspondiente.");
        return;
    }

    if (simbolo == ')') {
        esperado = '(';
    } else if (simbolo == '}') {
        esperado = '{';
    } else {
        esperado = '[';
    }

    if (pila[cima].simbolo != esperado) {
        registrar_diagnostico(linea, columna, ERROR, "Delimitadores",
                              "Los delimitadores no coinciden.");
        return;
    }
    cima--;
}

static void analizar_linea(const char *texto, int numero_linea) {
    int dentro_cadena = 0;
    int dentro_caracter = 0;
    int escape = 0;

    for (int i = 0; texto[i] != '\0'; i++) {
        char actual = texto[i];
        char siguiente = texto[i + 1];

        if (dentro_comentario_bloque) {
            if (actual == '*' && siguiente == '/') {
                dentro_comentario_bloque = 0;
                i++;
            }
            continue;
        }

        if (escape) {
            escape = 0;
            continue;
        }

        if ((dentro_cadena || dentro_caracter) && actual == '\\') {
            escape = 1;
            continue;
        }

        if (!dentro_caracter && actual == '"') {
            dentro_cadena = !dentro_cadena;
            continue;
        }

        if (!dentro_cadena && actual == '\'') {
            dentro_caracter = !dentro_caracter;
            continue;
        }

        if (dentro_cadena || dentro_caracter) {
            continue;
        }

        if (actual == '/' && siguiente == '/') {
            break;
        }

        if (actual == '/' && siguiente == '*') {
            dentro_comentario_bloque = 1;
            i++;
            continue;
        }

        if (actual == '(' || actual == '{' || actual == '[') {
            apilar_delimitador(actual, numero_linea, i + 1);
        } else if (actual == ')' || actual == '}' || actual == ']') {
            cerrar_delimitador(actual, numero_linea, i + 1);
        }
    }
}

static void finalizar_analisis_lexico(int ultima_linea) {
    if (dentro_comentario_bloque) {
        registrar_diagnostico(ultima_linea, 1, ERROR, "Comentarios",
                              "Existe un comentario de bloque sin cerrar.");
    }

    while (cima >= 0) {
        registrar_diagnostico(pila[cima].linea, pila[cima].columna,
                              ERROR, "Delimitadores",
                              "Existe un delimitador de apertura sin cerrar.");
        cima--;
    }
}

static void mostrar_estadisticas_archivo(int lineas, int vacias, int contenido) {
    printf("\n========== ESTADISTICAS DEL ARCHIVO ==========\n");
    printf("Total de lineas:             %d\n", lineas);
    printf("Lineas vacias:               %d\n", vacias);
    printf("Lineas con contenido:        %d\n", contenido);
}

static void mostrar_metricas_adicionales(
    long long caracteres, int longitud_maxima, int linea_maxima
) {
    printf("\n========== METRICAS ADICIONALES ==============\n");
    printf("Total de caracteres:         %lld\n", caracteres);
    printf("Longitud maxima de linea:    %d\n", longitud_maxima);
    printf("Numero de linea mas larga:   %d\n", linea_maxima);
}

static void mostrar_espacios_y_tab(long long total_espacios, long long total_tab) {
    printf("\n========== ESPACIOS Y TABULACIONES ===========\n");
    printf("Total de espacios:           %lld\n", total_espacios);
    printf("Total de tabulaciones:       %lld\n", total_tab);
}

static void mostrar_estadisticas_comentarios(int lineas_comentario) {
    printf("\n========== ANALISIS DE COMENTARIOS ===========\n");
    printf("Lineas que contienen comentarios: %d\n", lineas_comentario);
}

static void mostrar_resultados_propios(void) {
    printf("\n========== RESULTADOS DEL ANALISIS ===========\n");

    if (total_diagnosticos == 0) {
        printf("No se detectaron errores propios del analizador.\n");
        return;
    }

    for (int i = 0; i < total_diagnosticos; i++) {
        Diagnostico *d = &diagnosticos[i];
        printf("[%s] Linea %d, columna %d: %s\n",
               d->severidad == ERROR ? "ERROR" : "ADVERTENCIA",
               d->linea, d->columna, d->descripcion);
    }
}

static void revisar_con_gcc(const char *archivo) {
    printf("\n========== VERIFICACION CON GCC ==============\n");

    pid_t proceso = fork();
    if (proceso < 0) {
        perror("No se pudo iniciar el proceso GCC");
        return;
    }

    if (proceso == 0) {
        execlp("gcc", "gcc", "-std=c11", "-Wall", "-Wextra",
               "-Wpedantic", "-fsyntax-only", archivo, (char *)NULL);
        perror("No se pudo ejecutar GCC");
        _exit(127);
    }

    int estado;
    if (waitpid(proceso, &estado, 0) < 0) {
        perror("Error al esperar el proceso GCC");
        return;
    }

    if (WIFEXITED(estado) && WEXITSTATUS(estado) == 0) {
        gcc_correcto = 1;
        printf("GCC no encontro errores de compilacion.\n");
    } else {
        gcc_correcto = 0;
        printf("GCC reporto errores o no pudo completar la revision.\n");
    }
}

static void mostrar_resumen_final(void) {
    int errores = 0;
    int advertencias = 0;

    for (int i = 0; i < total_diagnosticos; i++) {
        if (diagnosticos[i].severidad == ERROR) {
            errores++;
        } else {
            advertencias++;
        }
    }

    printf("\n=============== RESUMEN FINAL =================\n");
    printf("Errores detectados:       %d\n", errores);
    printf("Advertencias detectadas:  %d\n", advertencias);

    if (errores == 0 && advertencias == 0 && gcc_correcto) {
        printf("\nCODIGO CORRECTO\n");
    } else {
        printf("\nSE DETECTARON OBSERVACIONES EN EL CODIGO\n");
    }
}

static void mostrar_reporte_general(
    int total_lineas, int lineas_vacias,
    int lineas_con_contenido, int lineas_comentario
) {
    double porcentaje_comentarios = 0.0;
    double porcentaje_contenido = 0.0;

    if (total_lineas > 0) {
        porcentaje_comentarios =
            (double)lineas_comentario * 100.0 / total_lineas;
        porcentaje_contenido =
            (double)lineas_con_contenido * 100.0 / total_lineas;
    }

    printf("\n===============================================\n");
    printf("              REPORTE GENERAL FINAL            \n");
    printf("===============================================\n");
    printf("Total de lineas analizadas:       %d\n", total_lineas);
    printf("Lineas vacias:                    %d\n", lineas_vacias);
    printf("Lineas con contenido:             %d\n", lineas_con_contenido);
    printf("Lineas con comentarios:           %d\n", lineas_comentario);
    printf("\nPorcentaje de lineas con contenido: %.2f%%\n",
           porcentaje_contenido);
    printf("Porcentaje de lineas con comentarios: %.2f%%\n",
           porcentaje_comentarios);
    printf("\n-----------------------------------------------\n");
    printf("El analisis del archivo ha finalizado.\n");
    printf("Gracias por utilizar el analizador de codigo.\n");
    printf("===============================================\n");
}

int main(void) {
    char archivo[MAX_NOMBRE];
    char texto[MAX_LINEA];

    int total_lineas = 0;
    int lineas_vacias = 0;
    int lineas_con_contenido = 0;
    int lineas_comentario = 0;
    int longitud_maxima = 0;
    int linea_maxima = 0;

    long long total_caracteres = 0;
    long long total_espacios = 0;
    long long total_tab = 0;

    int dentro_bloque_comentario = 0;

    printf("===============================================\n");
    printf("       ANALIZADOR DE CODIGO FUENTE EN C        \n");
    printf("===============================================\n");
    printf("\nIngrese el nombre del archivo .c: ");

    if (fgets(archivo, sizeof(archivo), stdin) == NULL) {
        printf("No se pudo leer el nombre del archivo.\n");
        return 1;
    }

    archivo[strcspn(archivo, "\n")] = '\0';

    if (strlen(archivo) == 0) {
        printf("El nombre del archivo no puede estar vacio.\n");
        return 1;
    }

    FILE *entrada = fopen(archivo, "r");
    if (entrada == NULL) {
        perror("No se pudo abrir el archivo");
        return 1;
    }

    printf("\nAnalizando archivo: %s\n", archivo);
    printf("\n================ TABLA DE TOKENS ================\n");
    printf("%-18s | %-24s | %5s | %5s\n",
           "TIPO", "TOKEN", "LINEA", "COLUMNA");
    printf("---------------------------------------------------------------\n");

    while (fgets(texto, sizeof(texto), entrada) != NULL) {
        total_lineas++;

        int longitud = contar_caracteres_linea(texto);
        total_caracteres += longitud;

        if (es_linea_vacia(texto)) {
            lineas_vacias++;
        } else {
            lineas_con_contenido++;
        }

        if (longitud > longitud_maxima) {
            longitud_maxima = longitud;
            linea_maxima = total_lineas;
        }

        contar_espacios_y_tabulaciones(texto, &total_espacios, &total_tab);

        if (analizar_comentarios(texto, &dentro_bloque_comentario)) {
            lineas_comentario++;
        }

        tokenizar_linea(texto, total_lineas);
        analizar_linea(texto, total_lineas);
    }

    if (ferror(entrada)) {
        printf("\nOcurrio un error al leer el archivo.\n");
        fclose(entrada);
        return 1;
    }

    fclose(entrada);

    finalizar_analisis_lexico(total_lineas);

    mostrar_resumen_tokens();
    mostrar_estadisticas_archivo(total_lineas, lineas_vacias,
                                 lineas_con_contenido);
    mostrar_metricas_adicionales(total_caracteres, longitud_maxima,
                                 linea_maxima);
    mostrar_espacios_y_tab(total_espacios, total_tab);
    mostrar_estadisticas_comentarios(lineas_comentario);
    mostrar_resultados_propios();
    revisar_con_gcc(archivo);
    mostrar_resumen_final();
    mostrar_reporte_general(total_lineas, lineas_vacias,
                            lineas_con_contenido, lineas_comentario);

    return 0;
}
