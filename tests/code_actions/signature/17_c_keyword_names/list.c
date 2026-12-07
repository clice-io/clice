#include "list.h"
struct node {
    struct node* next;
};
void insert(struct node* new, struct node* head) { new->next = head; }
