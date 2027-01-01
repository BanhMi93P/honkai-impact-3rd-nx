#ifndef HF_COMPAT_SD2_ROOT_H
#define HF_COMPAT_SD2_ROOT_H

#include "hf_root.h"
#include <stdio.h>

static inline const char *cp_game_root(void) {
  return hf_root_dir();
}

#ifndef fopen_fake
#define fopen_fake  fopen
#define fclose_fake fclose
#endif

#endif /* HF_COMPAT_SD2_ROOT_H */
