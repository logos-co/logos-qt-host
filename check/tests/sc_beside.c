/* sc-beside: the shipped library's list, found beside this program. Prints "entries: N" or
 * "error: ..." (exit 1). It takes no arguments: nothing outside the program's location may name
 * the list (G1153), so the test runs it with arguments and an environment that would mislead. */
#include <stdio.h>

#include "lcn/stubcheck.h"

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  char err[512];
  lcn_tn_list *l = NULL;
  if (lcn_tn_load_beside_program(&l, err, sizeof err) != 0) {
    printf("error: %s\n", err);
    return 1;
  }
  printf("entries: %zu\n", lcn_tn_count(l));
  lcn_tn_free(l);
  return 0;
}
