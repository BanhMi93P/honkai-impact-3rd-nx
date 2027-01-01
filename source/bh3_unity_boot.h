#ifndef BH3_UNITY_BOOT_H
#define BH3_UNITY_BOOT_H

int  bh3_unity_preload_and_boot(void);
int  bh3_unity_step_frame(void);
void bh3_unity_inject_touch(int action, int count, const int *ids, const float *xs, const float *ys);
void bh3_unity_shutdown(void);

#endif /* BH3_UNITY_BOOT_H */
