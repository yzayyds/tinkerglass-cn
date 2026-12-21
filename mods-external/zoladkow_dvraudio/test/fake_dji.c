/* A pretended libapp_util.so: the RecordManager calls the hooks take over, through this library's GOT as DJI's does. */
#include <stdint.h>
#define STATE _ZN13RecordManager18setRecordStateByIDE21media_rec_record_id_e25media_rec_record_status_e
#define TIME _ZN13RecordManager19recTimeInfoChangeCbE21media_rec_record_id_e19media_rec_time_info
int dji_states, dji_times;
void STATE(void *self, int id, int status) { (void)self; (void)id; (void)status; dji_states++; }
void TIME(void *self, int id, int64_t a, int64_t b) { (void)self; (void)id; (void)a; (void)b; dji_times++; }
int _ZN13RecordManager18getGogglesRecordIDEv(void *self) { (void)self; return 0; }
void dji_state(int id, int status) { STATE(0, id, status); }
void dji_time(int id, int64_t ms) { TIME(0, id, ms, ms); }
