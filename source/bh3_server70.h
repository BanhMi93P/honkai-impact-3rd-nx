#ifndef BH3_SERVER70_H
#define BH3_SERVER70_H

/* Embedded Python 3.11 offline server70 (127.0.0.1:8081 HTTP + 127.0.0.1:16100 TCP).
 * Runs in a dedicated background pthread using in-process bh3_vloop sockets. */
int  bh3_server70_start(void);
int  bh3_server70_is_ready(void);
void bh3_server70_shutdown(void);

#endif /* BH3_SERVER70_H */
