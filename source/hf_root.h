#ifndef HF_ROOT_H
#define HF_ROOT_H

#include <stddef.h>

#define HF_ROOT_DEFAULT "sdmc:/switch/Honkai-Impact-3rd-nx"

void hf_root_init(int argc, char **argv);
const char *hf_root_dir(void);
int hf_root_path(char *out, size_t cap, const char *rel);

#endif /* HF_ROOT_H */
