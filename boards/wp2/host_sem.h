// figOS's toolkit records what it drew for its simulator's checks (ui/sem.h includes this under HOST). On the watch
// there is nothing to record: every hook is empty, and the parts and kinds keep their simulator values.
#pragma once
typedef enum { SEM_TEXT, SEM_TARGET, SEM_BAR, SEM_BOX, SEM_SPILL, SEM_LISTEND } sem_kind_t;
typedef enum { SEM_PART_SCREEN, SEM_PART_CHROME, SEM_PART_OVERLAY } sem_part_t;
#define host_sem_layer_name(...) ((void)0)
#define host_sem_text_layer(...) ((void)0)
#define host_sem_curved(...) ((void)0)
#define host_sem_target(...) ((void)0)
#define host_sem_bar(...) ((void)0)
#define host_sem_part(p) ((void)(p), SEM_PART_SCREEN)
#define host_sem_box_push(...) ((void)0)
#define host_sem_mute_targets(...) ((void)0)
#define host_sem_box_pop() ((void)0)
#define host_sem_ink(...) ((void)0)
#define host_sem_listend(...) ((void)0)
#define host_sem_arc(...) ((void)0)
#define host_sem_time(in) ((void)(in))
#define host_sem_frame_begin() ((void)0)
#define host_sem_frame_keep() ((void)0)
