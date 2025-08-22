    #include <stdio.h>
    #include <stdlib.h>
    #include <ctype.h>
    #include <errno.h>
    #include <unistd.h>
    #include <string.h>
    #include <float.h>
    #include <math.h>
    #include <pthread.h>
    #include <time.h>
    #define ALPHABET_SIZE 256

    #define BUFFER_SIZE 1024    // Максимальный размер буфера для чтения строк из файла
    #define NUMBER_SIZE 128     // Максимальная длина числа в символах
    #define MAX_THREADS 200     // Максимальное количество потоков

    // Массив для хранения опорных элементов (pivots) для разбиения данных между потоками
    double pivots[MAX_THREADS - 1];

    // Индекс текущего опорного элемента и счетчик (использование зависит от контекста)
    size_t p = 0;
    size_t count = 0;

    // Структура для передачи данных в каждый поток
    typedef struct {
        int id; // Уникальный идентификатор потока
        double *samples;    // Указатель на вспомогательный массив
        double *data;         // Указатель на данные (например, выборку для определения pivots)
        int size;            // Размер данных в этом потоке
        double **bucket;      // Указатель на бакет (подмассив для сортировки)
        int *bucket_sizes;    // Указатель на массив размеров бакетов
        int error;            // Флаг ошибки (0 = OK, иначе код ошибки)
    } ThreadData;

    // Массив для записи смещений (offsets) при распределении данных между потоками
    int write_offsets[MAX_THREADS];

    // Барьер для синхронизации потоков
    pthread_barrier_t barrier;

    pthread_mutex_t mutex;

    // Массив структур с данными для каждого потока
    ThreadData thread_data[MAX_THREADS];

    // Определение цвета узла: RED (красный) или BLACK (чёрный)
    typedef enum { RED, BLACK } Color;

    // Структура узла красно-чёрного дерева
    typedef struct Node2 {
        double key; // Ключ (значение) узла
        Color color; // Цвет узла (RED/BLACK)
        struct Node2 *left; // Указатель на левого потомка
        struct Node2 *right; // Указатель на правого потомка
        struct Node2 *parent; // Указатель на родителя
    } Node2;

    Node2 *root = NULL;  // Корень дерева (изначально пуст)
    Node2 *nil = NULL;   // Фиктивный листовой узел (sentinel)


    /**
     * @brief Инициализирует специальный nil-узел (sentinel) для красно-черного дерева
     * @details Создает узел-заглушку, который используется вместо NULL.
     *          Устанавливает цвет BLACK и инициализирует все указатели на себя.
     * @note Должна вызываться перед созданием дерева
     */
    void init_nil() {
        nil = malloc(sizeof(Node2));
        if (!nil) {
            fprintf(stderr, "Ошибка выделения памяти под nil\n");
            exit(EXIT_FAILURE);
        }
        nil->color = BLACK;
        nil->left = nil->right = nil->parent = nil;
        nil->key = 0.0;
    }

    /**
     * @brief Создает новый узел красно-черного дерева
     * @param key Ключ (значение) для нового узла
     * @return Указатель на созданный узел
     * @warning Новые узлы всегда создаются красного цвета (RED)
     * @exception Завершает программу при ошибке выделения памяти
     */
    Node2* create_node2(double key) {
        Node2 *new_node = malloc(sizeof(Node2));
        if (!new_node) {
            fprintf(stderr, "Ошибка выделения памяти под узел\n");
            exit(EXIT_FAILURE);
        }

        new_node->key = key;
        new_node->color = RED;
        new_node->left = new_node->right = nil;
        new_node->parent = nil;
        return new_node;
    }

    /**
     * @brief Находит дедушку указанного узла
     * @param curr Указатель на узел для поиска
     * @return Указатель на дедушку или nil если дедушки не существует
     */
    Node2* grandparent(Node2 *curr) {
        if (curr == nil || curr->parent == nil) return nil;
        return curr->parent->parent;
    }

    /**
     * @brief Находит дядю указанного узла (брата родителя)
     * @param curr Указатель на узел для поиска
     * @return Указатель на дядю или nil если дяди не существует
     */
    Node2* uncle_search(Node2 *curr) {
        Node2* gp = grandparent(curr);
        if (gp == nil) return nil;
        return (curr->parent == gp->left) ? gp->right : gp->left;
    }

    /**
     * @brief Выполняет правый поворот вокруг указанного узла
     * @param curr Узел, вокруг которого выполняется поворот
     * @note Обновляет связи родитель-потомок и может изменить корень дерева
     */
    void right_rotate(Node2* curr) {
        Node2 *temp = curr->left;

        temp->parent = curr->parent;
        if (curr->parent != nil) {
            if (curr->parent->left == curr) curr->parent->left = temp;
            else curr->parent->right = temp;
        }
        else root = temp;

        curr->left = temp->right;
        if (temp->right != nil) temp->right->parent = curr;

        curr->parent = temp;
        temp->right = curr;
    }


    /**
     * @brief Выполняет левый поворот вокруг указанного узла
     * @param curr Узел, вокруг которого выполняется поворот
     * @note Обновляет связи родитель-потомок и может изменить корень дерева
     */
    void left_rotate(Node2* curr) {
        Node2 *temp = curr->right;

        temp->parent = curr->parent;
        if (curr->parent != nil) {
            if (curr->parent->left == curr) curr->parent->left = temp;
            else curr->parent->right = temp;
        }
        else root = temp;

        curr->right = temp->left;
        if (temp->left != nil) temp->left->parent = curr;

        curr->parent = temp;
        temp->left = curr;
    }


    /**
     * @brief Восстанавливает свойства красно-черного дерева после вставки
     * @param z Вновь вставленный узел, с которого начинается проверка
     * @details Обрабатывает 4 случая нарушения свойств дерева:
     *          1. Дядя красный
     *          2. Дядя черный, узел - правый потомок
     *          3. Дядя черный, узел - левый потомок
     *          4. Достигнут корень дерева
     */
    void fix_insert(Node2 *z) {
        while (z->parent->color == RED && z->parent->parent != nil) {
            if (z->parent == z->parent->parent->left) {
                Node2 *uncle = uncle_search(z);
                Node2 *grand_parent = grandparent(z);

                if (uncle->color == RED) { //При вставке нарушилось свойство: два красных узла подряд, и дядя узла красный.
                    z->parent->color = BLACK; // Исправление: перекрашиваем родителя, дядю и дедушку.
                    uncle->color = BLACK;
                    grand_parent->color = RED;
                    z = grand_parent; //Итеративно проверяем, не нарушены ли свойства красно-чёрного дерева для узла-деда
                } else {
                    if (z == z->parent->right) { // Новый узел и его родитель находятся по разные стороны относительно деда.
                        z = z->parent;           // Выполняем поворот вокруг родителя, чтобы свести ситуацию к случаю,
                        left_rotate(z);          // когда узел и родитель находятся по одну сторону.
                    }

                    z->parent->color = BLACK; //При вставке нарушилось свойство: два красных узла подряд, и дядя узла черный.
                    grand_parent->color = RED; // Исправление: перекрашиваем родителя, дедушку.
                    right_rotate(grand_parent); // Правый или левый поворот, в зависимости от того, в каком поддереве находится родитель узла.
                }
            }
            else {
                Node2 *uncle = uncle_search(z);
                Node2 *grand_parent = grandparent(z);

                if (uncle->color == RED) { //При вставке нарушилось свойство: два красных узла подряд, и дядя узла красный.
                    z->parent->color = BLACK; // Исправление: перекрашиваем родителя, дядю и дедушку.
                    uncle->color = BLACK;
                    grand_parent->color = RED;
                    z = grand_parent; //Итеративно проверяем, не нарушены ли свойства красно-чёрного дерева для узла-деда
                } else {
                    if (z == z->parent->left) { // Новый узел и его родитель находятся по разные стороны относительно деда.
                        z = z->parent;          // Выполняем поворот вокруг родителя, чтобы свести ситуацию к случаю,
                        right_rotate(z);        // когда узел и родитель находятся по одну сторону.
                    }

                    z->parent->color = BLACK; //При вставке нарушилось свойство: два красных узла подряд, и дядя узла черный.
                    grand_parent->color = RED; // Исправление: перекрашиваем родителя, дедушку.
                    left_rotate(grand_parent);
                }
            }
        }

        if (root != nil) root->color = BLACK; //Дерево изначально было пустым, вставили новый узел в корень.
    }


    /**
     * @brief Вставляет новый узел с заданным ключом в дерево
     * @param key Ключ для вставки
     * @note Вызывает fix_insert() для восстановления свойств дерева
     */
    void insert(double key) {
        Node2 *z = create_node2(key);
        Node2 *y = nil;
        Node2 *x = root;

        while (x != nil) {
            y = x;
            if (z->key < x->key) x = x->left;
            else x = x->right;
        }

        z->parent = y;

        if (y == nil) root = z;
        else if (z->key < y->key) y->left = z;
        else y->right = z;

        fix_insert(z);
    }

    /**
     * @brief Находит брата указанного узла
     * @param curr Узел для которого ищется брат
     * @return Указатель на брата или nil если брата нет
     */
    Node2 *sibling(Node2 *curr) {
        if (curr == curr->parent->left) return curr->parent->right;
        return curr->parent->left;
    }

    /**
     * @brief Находит узел с минимальным ключом в поддереве
     * @param x Корень поддерева для поиска
     * @return Указатель на узел с минимальным ключом
     */
    Node2* tree_min(Node2 *x) {
        while (x->left != nil)
            x = x->left;
        return x;
    }


    /**
     * @brief Заменяет один узел другим в дереве
     * @param u Узел, который нужно заменить
     * @param v Узел, на который происходит замена
     * @note Обновляет связи с родителем, но не связи потомков
     */
    void rb_transplant(Node2 *u, Node2 *v) {
        if (u->parent == nil)
            root = v;
        else if (u == u->parent->left)
            u->parent->left = v;
        else
            u->parent->right = v;

        v->parent = u->parent;
    }

    /**
     * @brief Ищет узел с заданным ключом в дереве
     * @param key Ключ для поиска
     * @return Указатель на найденный узел или nil если узел не найден
     */
    Node2* search_node(double key) {
        Node2 *cur = root;
        while (cur != nil && cur->key != key) {
            if (key < cur->key) cur = cur->left;
            else cur = cur->right;
        }
        return cur;
    }


    /**
     * @brief Восстанавливает свойства дерева после удаления узла
     * @param double_black Узел, с которого начинается балансировка
     * @details Обрабатывает 6 случаев нарушения свойств дерева
     */
    void rb_fix_delete(Node2 *double_black) {
        while (double_black != root && double_black->color == BLACK) {

            if (double_black == double_black->parent->left) {
                Node2 *sibling = double_black->parent->right;

                if (sibling->color == RED) {
                    sibling->color = BLACK;
                    double_black->parent->color = RED;
                    left_rotate(double_black->parent);
                    sibling = double_black->parent->right;
                }

                if (sibling->left->color == BLACK && sibling->right->color == BLACK) {
                    sibling->color = RED;
                    double_black = double_black->parent;
                } else {

                    if (sibling->right->color == BLACK) {
                        sibling->left->color = BLACK;
                        sibling->color = RED;
                        right_rotate(sibling);
                        sibling = double_black->parent->right;
                    }


                    sibling->color = double_black->parent->color;
                    double_black->parent->color = BLACK;
                    sibling->right->color = BLACK;
                    left_rotate(double_black->parent);
                    double_black = root;
                }

            } else {
                Node2 *sibling = double_black->parent->left;

                if (sibling->color == RED) {
                    sibling->color = BLACK;
                    double_black->parent->color = RED;
                    right_rotate(double_black->parent);
                    sibling = double_black->parent->left;
                }

                if (sibling->left->color == BLACK && sibling->right->color == BLACK) {
                    sibling->color = RED;
                    double_black = double_black->parent;
                } else {
                    if (sibling->left->color == BLACK) {
                        sibling->right->color = BLACK;
                        sibling->color = RED;
                        left_rotate(sibling);
                        sibling = double_black->parent->left;
                    }

                    sibling->color = double_black->parent->color;
                    double_black->parent->color = BLACK;
                    sibling->left->color = BLACK;
                    right_rotate(double_black->parent);
                    double_black = root;
                }
            }
        }
        double_black->color = BLACK;
    }


    /**
     * @brief Удаляет узел с заданным ключом из дерева
     * @param key Ключ узла для удаления
     * @note Вызывает rb_fix_delete() при необходимости балансировки
     */
    void rb_delete(double key) {
        Node2 *target = search_node(key);
        if (target == nil) return;

        Node2 *removed     = target;
        Color removed_col  = removed->color;
        Node2 *fixup_node;

        if (target->left == nil) {
            fixup_node = target->right;
            rb_transplant(target, target->right);

        } else if (target->right == nil) {
            fixup_node = target->left;
            rb_transplant(target, target->left);

        }
        else {
            removed = tree_min(target->right);
            removed_col = removed->color;
            fixup_node  = removed->right;

            if (removed->parent == target) {
                fixup_node->parent = removed;
            } else {
                rb_transplant(removed, removed->right);
                removed->right = target->right;
                removed->right->parent = removed;
            }

            rb_transplant(target, removed);
            removed->left = target->left;
            removed->left->parent = removed;
            removed->color = target->color;
        }

        free(target);

        if (removed_col == BLACK)  rb_fix_delete(fixup_node);
    }

    /**
     * @brief Рекурсивно освобождает память, занятую деревом
     * @param node Корень поддерева для удаления
     */
    void free_tree(Node2 *node) {
        if (node == nil) return;
        free_tree(node->left);
        free_tree(node->right);
        free(node);
    }


    /**
     * @brief Экспортирует дерево в формат DOT для Graphviz
     * @param file Файловый дескриптор для записи
     * @param node Текущий узел для экспорта (начинать с корня)
     */
    void export_to_dot(FILE *file, Node2 *node) {
        if (node == nil) return;

        fprintf(file, "  \"%p\" [label=\"%.2f\", style=filled, fillcolor=%s];\n",
                (void*)node, node->key, node->color == RED ? "red" : "black");

        if (node->left != nil) {
            fprintf(file, "  \"%p\" -> \"%p\";\n", (void*)node, (void*)node->left);
            export_to_dot(file, node->left);
        } else {
            fprintf(file, "  null_left_%p [shape=point];\n", (void*)node);
            fprintf(file, "  \"%p\" -> null_left_%p;\n", (void*)node, (void*)node);
        }

        if (node->right != nil) {
            fprintf(file, "  \"%p\" -> \"%p\";\n", (void*)node, (void*)node->right);
            export_to_dot(file, node->right);
        } else {
            fprintf(file, "  null_right_%p [shape=point];\n", (void*)node);
            fprintf(file, "  \"%p\" -> null_right_%p;\n", (void*)node, (void*)node);
        }
    }

    /**
     * @brief Генерирует файл описания дерева для Graphviz
     * @param filename Имя файла для сохранения
     * @exception Выводит сообщение об ошибке при невозможности открыть файл
     */
    void generate_graphviz(const char *filename) {
        FILE *file = fopen(filename, "w");
        if (!file) {
            perror("Ошибка открытия файла");
            return;
        }

        fprintf(file, "digraph RBTree {\n");
        fprintf(file, "  node [shape=circle, fontcolor=white, fontname=\"Arial\"];\n");

        if (root != nil) {
            export_to_dot(file, root);
        } else {
            fprintf(file, "  \"Дерево пусто\" [shape=plaintext];\n");
        }

        fprintf(file, "}\n");
        fclose(file);
    }

    /**
     * Структура узла двусвязного списка
     * Содержит указатели на данные и соседние узлы
     */
    typedef struct Node {
        void *data;         // Указатель на данные узла
        struct Node* prev;  // Указатель на предыдущий узел
        struct Node* next;  // Указатель на следующий узел
    } Node;

    /**
     * Структура двусвязного списка
     * Управляет всей структурой списка и хранит данные о списке
     */
    typedef struct DoubleLinkedList {
        Node *head;         // Указатель на первый узел списка
        Node *tail;         // Указатель на последний узел списка
        size_t data_size;   // Размер элемента данных в байтах
        size_t count;       // Количество элементов в списке
    } DoubleLinkedList;

    // Глобальная переменная - указатель на двусвязный список
    DoubleLinkedList *list;

    /**
     * Создает новый узел списка с заданными данными
     * @param data Указатель на данные для узла
     * @param data_size Размер данных в байтах
     * @return Указатель на созданный узел, либо завершает программу при ошибке
     */
    Node* create_node(const void* data, size_t data_size) {
        Node* new_node = (Node*)malloc(sizeof(Node));
        if (!new_node) {
            fprintf(stderr, "Ошибка выделения памяти под узел\n");
            exit(EXIT_FAILURE);
        }

        new_node->data = malloc(data_size);
        if (!new_node->data) {
            fprintf(stderr, "Ошибка выделения памяти под данные\n");
            free(new_node);
            exit(EXIT_FAILURE);
        }

        memcpy(new_node->data, data, data_size);
        new_node->prev = NULL;
        new_node->next = NULL;
        return new_node;
    }

    /**
     * Создает новый двусвязный список
     * @param data_size Размер одного элемента данных в байтах
     * @return Указатель на созданный список, либо завершает программу при ошибке
     */
    DoubleLinkedList* create_queue(size_t data_size) {
        DoubleLinkedList* queue = (DoubleLinkedList*)malloc(sizeof(DoubleLinkedList));
        if (!queue) {
            fprintf(stderr, "Ошибка выделения памяти под очередь\n");
            exit(EXIT_FAILURE);
        }

        queue->head = NULL;
        queue->tail = NULL;
        queue->data_size = data_size;
        queue->count = 0;
        return queue;
    }
    /**
     * Добавляет элемент в очередь (операция enqueue)
     * @param list Указатель на список
     * @param data Указатель на данные для добавления
     */
    void enqueue(DoubleLinkedList* list, const void* data) {
        Node* new_node = create_node(data, list->data_size);

        if (list->tail == NULL) {
            list->head = new_node;
            list->tail = new_node;
        } else {
            new_node->prev = list->tail;
            list->tail->next = new_node;
            list->tail = new_node;
        }
        list->count++;
    }

    /**
     * Извлекает данные из очереди
     * @param list Указатель на список
     * @param output Указатель для сохранения извлеченных данных
     * @return 1 при успехе, 0 если список пуст или current не установлен
     */
    int dequeue(DoubleLinkedList* list, void* output) {
        if (!list || !list->head) {
            fprintf(stderr, "Очередь пуста\n");
            return 0;
        }

        memcpy(output, list->head->data, list->data_size);

        Node* old_head = list->head;
        list->head = old_head->next;

        if (list->head) {
            list->head->prev = NULL;
        } else {
            list->tail = NULL;
        }

        free(old_head->data);
        free(old_head);
        list->count--;
        return 1;
    }

    typedef void (*PrintFunc)(const void*);

    /**
     * Функция для печати double значения
     * @param data Указатель на данные типа double
     */
    void print_double(const void* data) {
        printf("%lf", *(const double*)data);
    }


    /**
     * Функция для печати элементов очереди
     * @param list Указатель на список
     * @param print Функция для печати одного элемента
     */
    void print_queue(DoubleLinkedList* list, PrintFunc print) {
        const Node* current = list->head;
        printf("Очердь:\n[\n");
        while (current != NULL) {
            print(current->data);
            printf("\n");
            current = current->next;
        }
        printf("]\n");
    }

    /**
     * Очищает очердь, освобождая всю занятую память
     * @param list Указатель на список для очистки
     */
    void clear_queue(DoubleLinkedList* list) {
        if (!list) return;

        Node* current = list->head;
        while (current) {
            Node* next = current->next;
            free(current->data);
            free(current);
            current = next;
        }

        list->head = NULL;
        list->tail = NULL;
        list->count = 0;
    }

    /**
     * Выводит массив чисел без лишних нулей
     * @param arr Указатель на массив
     * @param start Начальный индекс
     * @param end Конечный индекс
     */
    void print_numbers_clean(const double* arr, int start, int end) {
        for (int i = start; i < end; i++) {
            if (fabs(arr[i] - round(arr[i])) < 1e-9) {
                printf("%.0f", arr[i]);
            }
            else {
                char buf[32];
                snprintf(buf, sizeof(buf), "%.10f", arr[i]);

                // Удаляем лишние нули
                char *p = buf + strlen(buf) - 1;
                while (*p == '0' && p > buf) p--;
                if (*p == '.') p--;

                printf("%.*s", (int)(p - buf + 1), buf);
            }
            if (i != count - 1) printf(", ");
        }
        printf("\n");
    }

    /**
     * Проверяет потерю точности при преобразовании строки в double
     * @param original Исходная строка
     * @param converted Преобразованное число
     * @return 1, если была потеря точности, 0 иначе
     */
    int check_precision_loss(const char *original, double converted) {
        char buf[NUMBER_SIZE];
        snprintf(buf, sizeof(buf), "%.*g", DBL_DECIMAL_DIG, converted);

        char *end;
        double reconverted = strtod(buf, &end);

        if (reconverted != converted || *end != '\0') {
            return 1;
        }

        // Нормализуем представление чисел для точного сравнения
        char original_normalized[NUMBER_SIZE];
        char buf_normalized[NUMBER_SIZE];

        snprintf(original_normalized, sizeof(original_normalized), "%.*g", DBL_DECIMAL_DIG, strtod(original, NULL));
        snprintf(buf_normalized, sizeof(buf_normalized), "%.*g", DBL_DECIMAL_DIG, converted);

        if (strcmp(original_normalized, buf_normalized) != 0) {
            return 1;
        }

        return 0;
    }

    /**
     * Проверяет валидность строки как числа double
     * @param str Входная строка
     * @param endptr Указатель на первый невалидный символ
     * @return 1, если строка валидна, 0 иначе
     */
    int is_valid_double(const char *str, char **endptr) {
        errno = 0;
        char *local_end;
        double val = strtod(str, &local_end);
        *endptr = local_end;

        if (str == local_end) {
            return 0;  // Не удалось преобразовать
        }

        if (errno == ERANGE) {
            errno = 0;
            return 0;  // Переполнение
        }

        if (check_precision_loss(str, val) != 0) return 0;  // Потеря точности

        return 1;
    }

    /**
     * Подсчитывает количество валидных чисел double в файле
     * @param file Указатель на файл
     * @return Количество чисел или -1 при ошибке
     */
    size_t count_valid_doubles(FILE *file) {
        size_t count = 0;
        char buffer[BUFFER_SIZE];
        char number_buffer[NUMBER_SIZE] = {0};
        size_t num_buf_pos = 0;
        int in_number = 0;

        while (fgets(buffer, sizeof(buffer), file)) {
            char *ptr = buffer;

            while (*ptr) {
                if (isspace(*ptr)) {
                    if (in_number) {
                        number_buffer[num_buf_pos] = '\0';
                        char *endptr;

                        if (!is_valid_double(number_buffer, &endptr)) {
                            fprintf(stderr, "Ошибка: некорректное число '%s'\n", number_buffer);
                            return -1;
                        }

                        count++;
                        num_buf_pos = 0;
                        in_number = 0;
                    }
                    ptr++;
                    continue;
                }

                if (*ptr == ',') {
                    if (in_number) {
                        number_buffer[num_buf_pos] = '\0';
                        char *endptr;
                        if (!is_valid_double(number_buffer, &endptr)) {
                            fprintf(stderr, "Ошибка: некорректное число '%s'\n", number_buffer);
                            return -1;
                        }
                        count++;
                        num_buf_pos = 0;
                        in_number = 0;
                    }
                    ptr++;
                    continue;
                }

                if (num_buf_pos >= NUMBER_SIZE - 1) {
                    fprintf(stderr, "Ошибка: число слишком длинное\n");
                    return -1;
                }
                number_buffer[num_buf_pos++] = *ptr;
                in_number = 1;
                ptr++;
            }

            if (in_number && feof(file)) {
                number_buffer[num_buf_pos] = '\0';
                char *endptr;
                if (!is_valid_double(number_buffer, &endptr)) {
                    fprintf(stderr, "Ошибка: некорректное число '%s'\n", number_buffer);
                    return -1;
                }
                count++;
            }
        }

        if (in_number) {
            number_buffer[num_buf_pos] = '\0';
            char *endptr;
            if (!is_valid_double(number_buffer, &endptr)) {
                fprintf(stderr, "Ошибка: некорректное число '%s'\n", number_buffer);
                return -1;
            }
            count++;
        }

        return count;
    }

    /**
     * Читает элементы из файла в стек
     * @param filename Имя файла
     * @param list Указатель на структуру двусвязного списка
     * @return 0 при успехе, -1 при ошибке
     */
    int read_array_from_file(const char* filename, DoubleLinkedList* list) {
        FILE* file = fopen(filename, "r");
        if (file == NULL) {
            perror("Ошибка открытия файла");
            return -1;
        }

        size_t count = count_valid_doubles(file);

        if (count == -1 || count == 0) {
            fclose(file);
            return -1;
        }

        double temp = 0;

        rewind(file);
        for (size_t i = 0; i < count; i++) {
            if (fscanf(file, "%lf,", &temp) != 1) {
                fprintf(stderr, "Ошибка чтения элемента %zu\n", i);
                fclose(file);
                return -1;
            }
            enqueue(list, &temp);
        }

        fclose(file);
        return 0;
    }

    /**
     * Обменивает значениями два элемента массива
     * @param a Указатель на первый элемент
     * @param b Указатель на второй элемент
     */
    void swap(double* a, double* b) {
        double temp = *a;
        *a = *b;
        *b = temp;
    }

    /**
     * Функция разделения для быстрой сортировки
     * @param array Указатель на массив
     * @param low Нижний индекс
     * @param high Верхний индекс
     * @return Индекс опорного элемента
     */
    int partition(double *array, int low, int high) {
        double pivot = array[high];
        int i = low - 1;

        for (int j = low; j < high; j++) {
            if (array[j] <= pivot) {
                i++;
                swap(&array[i], &array[j]);
            }
        }
        swap(&array[i + 1], &array[high]);
        return (i + 1);
    }

    /**
     * Реализация алгоритма быстрой сортировки
     * @param array Указатель на массив
     * @param low Нижний индекс
     * @param high Верхний индекс
     */
    void quickSort(double *array, int low, int high) {
        if (low < high) {
            int pi = partition(array, low, high);
            quickSort(array, low, pi - 1);
            quickSort(array, pi + 1, high);
        }
    }

    /**
     * Потоковая функция для алгоритма PSRS (Parallel Sorting by Regular Sampling)
     * Выполняет локальную сортировку части данных и участвует в параллельной сборке
     * @param arg Указатель на идентификатор потока
     */
    void* psrs_thread(void* arg) {
        int id = *(int*)arg;
        int chunk_size = list->count / p;
        int start = id * chunk_size;
        int end = (id == p - 1) ? list->count : start + chunk_size;
        int count_chunck = (end - start);

        pthread_barrier_wait(&barrier);

        thread_data[id].data = malloc(count_chunck * sizeof(double));

        for (int i = 0; i < count_chunck; i++) {
            double temp;
            pthread_mutex_lock(&mutex);
            dequeue(list, &temp);
            pthread_mutex_unlock(&mutex);
            thread_data[id].data[i] = temp;
        }

        quickSort(thread_data[id].data, 0, count_chunck - 1);

        double* samples = malloc(p * sizeof(double));
        for (int i = 0; i < p; i++) {
            int idx = start + i * (chunk_size / p);
            if (idx >= end) idx = end - 1;
            samples[i] = thread_data[id].data[idx%chunk_size];
        }

        thread_data[id].samples = samples;
        thread_data[id].size = p;
        thread_data[id].error = 0;

        pthread_barrier_wait(&barrier);

        if (id == 0) {
            double all_samples[MAX_THREADS * MAX_THREADS];

            int idx = 0;
            for (int i = 0; i < p; i++) {
                for (int j = 0; j < thread_data[i].size; j++) {
                    all_samples[idx++] = thread_data[i].samples[j];
                }
            }
            quickSort(all_samples, 0, idx - 1);
            for (int i = 0; i < p - 1; i++) {
                pivots[i] = all_samples[(i + 1) * p + p / 2 - 1];
            }
        }

        pthread_barrier_wait(&barrier);

        thread_data[id].bucket = malloc(p * sizeof(double*));
        thread_data[id].bucket_sizes = calloc(p, sizeof(int));
        for (int i = 0; i < p; i++) {
            thread_data[id].bucket[i] = malloc(count_chunck * sizeof(double));
        }

        for (int i = 0; i < count_chunck; i++) {
            double val = thread_data[id].data[i];

            int bucket_id = 0;
            while (bucket_id < p - 1 && val > pivots[bucket_id]) bucket_id++;
            thread_data[id].bucket[bucket_id][thread_data[id].bucket_sizes[bucket_id]++] = val;
        }

        free(thread_data[id].data);

        pthread_barrier_wait(&barrier);

        int total = 0;
        for (int i = 0; i < p; i++) total += thread_data[i].bucket_sizes[id];

        thread_data[id].data = malloc(total * sizeof(double));
        int indices[MAX_THREADS] = {0};

        for (int k = 0; k < total; k++) {
            double min_val = __DBL_MAX__;
            int min_idx = -1;

            for (int i = 0; i < p; i++) {
                if (indices[i] < thread_data[i].bucket_sizes[id]) {
                    double val = thread_data[i].bucket[id][indices[i]];
                    if (val < min_val) {
                        min_val = val;
                        min_idx = i;
                    }
                }
            }
            thread_data[id].data[k] = min_val;
            indices[min_idx]++;
        }

        thread_data[id].size = total;

        pthread_barrier_wait(&barrier);

        for (int i = 0; i < p; i++) {
            free(thread_data[id].bucket[i]);
        }
        free(thread_data[id].bucket);
        free(thread_data[id].bucket_sizes);

        return NULL;
    }

    /**
     * Главная функция сортировки PSRS (Parallel Sorting by Regular Sampling)
     * Организует параллельную сортировку с использованием нескольких потоков
     * @return 0 в случае успеха, -1 при ошибке создания потоков
     */
    int psrs_sort() {
        pthread_t threads[MAX_THREADS];
        int ids[MAX_THREADS];

        pthread_mutex_init(&mutex, NULL);
        pthread_barrier_init(&barrier, NULL, p);

        for (int i = 0; i < p; i++) {
            ids[i] = i;
            thread_data[i].id = i;
            if (pthread_create(&threads[i], NULL, psrs_thread, &ids[i]) != 0) {
                fprintf(stderr, "Ошибка создания потока %d\n", i);
                return -1;
            }
        }

        for (int i = 0; i < p; i++) {
            pthread_join(threads[i], NULL);
        }

        pthread_barrier_destroy(&barrier);

        list = create_queue(sizeof(double));

        for (int i = 0; i < p; i++) {
            for (int j = 0; j < thread_data[i].size; j++) {
                double temp = thread_data[i].data[j];
                enqueue(list, &temp);
            }
            free(thread_data[i].data);
        }

        return 0;
    }

    /**
     * Проверяет, является ли число целым (в пределах погрешности 1e-9).
     * @param num - число типа double для проверки
     * @return true, если число целое, false - если дробное
     */
    static bool is_integer(double num) {
        return fabs(num - round(num)) < 1e-9;
    }

    /**
     * Преобразует число double в строку с оптимизированным форматом:
     * @param num - число для преобразования
     * @return Указатель на строку (выделенную через malloc),
     *         или NULL при ошибке выделения памяти
     */
    static char* double_to_str(double num) {
        if (isnan(num)) {
            char* str = malloc(4);
            if (str) sprintf(str, "NaN");
            return str;
        }
        if (isinf(num)) {
            char* str = malloc(10);
            if (str) sprintf(str, num > 0 ? "Inf" : "-Inf");
            return str;
        }

        if (is_integer(num)) {
            char* str = malloc(32);
            if (!str) return NULL;
            sprintf(str, "%.0f", num);
            return str;
        }

        char buf[32];
        snprintf(buf, sizeof(buf), "%.10f", num);

        char* p = buf + strlen(buf) - 1;
        while (p > buf && *p == '0') p--;
        if (*p == '.') p--;

        char* str = malloc(p - buf + 2);
        if (!str) return NULL;
        snprintf(str, p - buf + 2, "%.*s", (int)(p - buf + 1), buf);
        return str;
    }

    /**
     * Преобразует стек (двусвязный список) чисел в строку
     * @param numbers - указатель на двусвязный список (очередь)
     * @param count - количество элементов для преобразования
     * @param precision - точность вывода
     * @return Указатель на строку (выделенную через malloc) в формате "число1, число2, ...",
     *         или NULL при ошибке
     */
    char* queue_to_str(DoubleLinkedList* numbers, int count, int precision) {
        if (numbers == NULL || count <= 0) {
            return NULL;
        }
        Node* temp = numbers->head;
        size_t total_size = 1;
        for (int i = 0; i < count; i++) {
            int num_size = snprintf(NULL, 0, "%.*f", precision, temp->data) + 1;
            if (num_size <= 0) return NULL;
            total_size += num_size + 1;
            temp = temp->next;
        }

        char* result = malloc(total_size);
        if (!result) return NULL;
        result[0] = '\0';

        temp = numbers->head;
        for (int i = 0; i < count; i++) {
            double var;
            memcpy(&var, temp->data, numbers->data_size);
            char* str = double_to_str(var);
            if (!str) {
                free(result);
                return NULL;
            }

            strcat(result, str);
            free(str);

            if (i < count - 1) {
                strcat(result, ", ");
            }
            temp = temp->next;
        }

        return result;
    }

    /**
     * @brief Строит таблицу "плохих символов" для алгоритма Бойера-Мура-Хорспула
     * @param pattern Подстрока (образец), которую ищем
     * @param pattern_len Длина образца
     * @param bad_char Массив для хранения таблицы плохих символов (должен иметь размер ALPHABET_SIZE)
     * @details Заполняет массив bad_char значениями, указывающими, на сколько позиций можно сдвинуться
     *          при несовпадении символа. Для символов, отсутствующих в образце, сдвиг равен длине образца.
     */
    void buildBadCharTable(const char* pattern, int pattern_len, int bad_char[ALPHABET_SIZE]) {
        for (int i = 0; i < ALPHABET_SIZE; i++) {
            bad_char[i] = pattern_len;
        }

        for (int i = 0; i < pattern_len - 1; i++) {
            bad_char[(unsigned char)pattern[i]] = pattern_len - 1 - i;
        }
    }

    /**
     * @brief Реализует поиск подстроки в списке по алгоритму Бойера-Мура
     * @param list Указатель на двусвязный список, в котором ищем
     * @param pattern Подстрока (образец) для поиска
     * @return Индекс элемента в списке, где найдено совпадение, или -1 если не найдено
     */
    int boyer_moore_search(DoubleLinkedList* list, const char* pattern) {
        if (!list || !pattern) return -1;

        char* text = queue_to_str(list, list->count, 15);
        if (!text) return -1;

        int text_len = strlen(text);
        int pattern_len = strlen(pattern);

        if (pattern_len == 0 || pattern_len > text_len) {
            free(text);
            return -1;
        }

        int bad_char[ALPHABET_SIZE];
        buildBadCharTable(pattern, pattern_len, bad_char);

        int i = 0;
        while (i <= text_len - pattern_len) {
            int j = pattern_len - 1;

            while (j >= 0 && pattern[j] == text[i + j]) {
                j--;
            }

            if (j < 0) {
                bool valid_start = (i == 0) || (i > 0 && text[i-1] == ' ');
                bool valid_end = (i + pattern_len == text_len) ||
                               (text[i + pattern_len] == ',');

                if (valid_start && valid_end) {
                    int comma_count = 0;
                    for (int k = 0; k < i; k++) {
                        if (text[k] == ',') comma_count++;
                    }
                    printf("%s\n", text);
                    free(text);
                    return comma_count;
                }
                i += 1;
            } else {
                i += bad_char[(unsigned char)text[i + pattern_len - 1]];
            }
        }
        printf("%s\n", text);

        free(text);
        return -1;
    }

    /**
     * Основная функция программы
     * @param argc Количество аргументов
     * @param argv Массив аргументов
     * @return Код завершения программы
     */
    int main(int argc, char *argv[]) {
        if (argc < 3) {
            printf("Использование: %s <путь к файлу> <количество потоков>\n", argv[0]);
            return 0;
        }

        const char *file_path = argv[1];
        char *endptr;

        // Парсим количество потоков
        unsigned long long tmp = strtoull(argv[2], &endptr, 10);
        if (*endptr != '\0' || errno == ERANGE || tmp == ULLONG_MAX) {
            fprintf(stderr, "Ошибка: количество потоков должно быть целым числом (1...200)\n");
            exit(EXIT_FAILURE);
        }

        p = (size_t)tmp;

        if (p == 0) {
            fprintf(stderr, "Ошибка: количество потоков должно быть положительным\n");
            exit(EXIT_FAILURE);
        }

        if (p <= 1 || p > 200) {
            fprintf(stderr, "Ошибка: неверное количество потоков. Должно быть больше 1 и не больше 200.\n");
            exit(EXIT_FAILURE);
        }

        list = create_queue(sizeof(double));

        if (read_array_from_file(file_path, list) == -1 || list->count <= 0) {
            fprintf(stderr, "Не удалось считать стек из файла.\n");
            exit(EXIT_FAILURE);
        }

        printf("Очередь успешна считана:\n");

        // Замеряем время сортировки
        clock_t start = clock();
        if (psrs_sort() != 0) {
            fprintf(stderr, "Ошибка: не удалось отсортировать очередь\n");
            exit(EXIT_FAILURE);
        }

        clock_t end = clock();
        double elapsed_time = (double)(end - start) / CLOCKS_PER_SEC;

        printf("Сортировка завершена: время сортировки - %lg\n", elapsed_time);

        printf("Введите число для поиска: ");

        char input_buffer[256];
        if (fgets(input_buffer, sizeof(input_buffer), stdin) == NULL) {
            fprintf(stderr, "Ошибка чтения ввода.\n");
            clear_queue(list);
            exit(EXIT_FAILURE);
        }

        input_buffer[strcspn(input_buffer, "\n")] = '\0';
        size_t size_targer = strcspn(input_buffer, "\0");

        errno = 0;
        double target = strtod(input_buffer, &endptr);

        if (errno == ERANGE) {
            fprintf(stderr, "Ошибка: введено число, выходящее за пределы диапазона double.\n");
            clear_queue(list);
            exit(EXIT_FAILURE);
        }

        if (endptr == input_buffer || *endptr != '\0') {
            fprintf(stderr, "Ошибка: введено не число.\n");
            clear_queue(list);
            exit(EXIT_FAILURE);
        }

        if (check_precision_loss(input_buffer, target) != 0) {
            fprintf(stderr, "Ошибка: потеря точности при преобразовании числа.\n");
            clear_queue(list);
            exit(EXIT_FAILURE);
        }

        int found_index = boyer_moore_search(list, input_buffer);

        if (found_index != -1) {
            printf("Число найдено на позиции %d (индексация с 0).\n", found_index);
        } else {
            printf("Число не найдено.\n");
        }


        init_nil();
        root = nil;
        int count = list->count;

        double back = __DBL_MIN__;

        for (int i = 0; i < count; i++) {
            double temp;
            dequeue(list, &temp);
            if (temp != back) insert(temp);
            back = temp;
        }

        char input[100];
        double number;

        printf("Вводите числа для удаления из дерева (для выхода введите 'q'):\n");

        while (1) {
            printf("> ");
            if (fgets(input, sizeof(input), stdin) == NULL) {
                break;
            }

            input[strcspn(input, "\n")] = '\0';

            if (strcmp(input, "q") == 0) {
                printf("Завершение ввода.\n");
                break;
            }

            number = strtod(input, &endptr);

            if (endptr == input || *endptr != '\0') {
                printf("Ошибка: введено не число. Попробуйте снова.\n");
                continue;
            }

            rb_delete(number);
        }

        printf("\"dot -Tpng rbtree.dot -o tree.png\" для преобразования rbtree.dot в png\n");
        generate_graphviz("rbtree.dot");

        clear_queue(list);
        free_tree(root);
        free(list);
        return 0;
    }
