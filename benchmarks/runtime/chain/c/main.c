#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Node Node;
struct Node {
  uint64_t v;
  Node *next;
};

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t a = strtoull(argv[1], NULL, 10);
  uint64_t n = strtoull(argv[2], NULL, 10);
  Node *head = NULL;
  for (uint64_t i = 0; i < n; i++) {
    Node *node = malloc(sizeof *node);
    if (node == NULL) return 1;
    node->v = i + a;
    node->next = head;
    head = node;
  }
  uint64_t acc = 0;
  for (Node *cur = head; cur != NULL; cur = cur->next) {
    acc += cur->v;
  }
  printf("%" PRIu64 "\n", acc);
  return 0;
}
