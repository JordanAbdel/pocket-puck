#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "ui.h"

/* The puck's own conversations, kept in the "chats" partition. All of it reads or writes flash:
 * call it only from a task whose stack is in internal RAM. */
void chats_init(void);
void chats_new(void);               /* saved once something has been said */
bool chats_open(uint32_t id);
void chats_add(const char *user, const char *reply);
const char *chats_history(void);    /* the open one as Responses API input items, without the [ ]; may be empty */
int chats_list(ui_item_t *items);   /* the newest first */
