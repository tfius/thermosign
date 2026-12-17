/**
 * @file sdlog.c
 * @brief Readings log on the microSD card (FAT): /sdcard/thermosign/YYYY-MM-DD.csv.
 *
 * A writer thread owns the card. Each record is appended with open/write/close, so a power
 * cut loses at most the line being written. Dates are local time (TZ_OFFSET_MIN); until the
 * clock is known (from the server) records go to nodate.csv with the uptime.
 */
#include <stdio.h>
#include <string.h>

#include "tal_api.h"
#include "tkl_fs.h"

#include "app_config.h"
#include "sdlog.h"

#define SD_MOUNT        "/sdcard"
#define SD_DIR          "/sdcard/thermosign"
#define QUEUE_LEN       16
#define MOUNT_RETRY_MS  (30 * 1000)
#define CSV_HEADER      "time,epoch,uptime_s,temp_c,humidity_pct,sensor,setpoint_c,heating,alarm,motion\n"

static THREAD_HANDLE sg_thrd = NULL;
static MUTEX_HANDLE sg_mutex = NULL;
static SEM_HANDLE sg_sem = NULL;
static SDLOG_REC_T sg_q[QUEUE_LEN];
static uint32_t sg_q_head = 0, sg_q_cnt = 0;
static volatile bool sg_mounted = false;
static volatile bool sg_ok = false;

/* days since 1970-01-01 -> y/m/d (Howard Hinnant's civil_from_days) */
static void __civil(int32_t z, int *y, int *m, int *d)
{
    int32_t era, doe, yoe, doy, mp;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yoe + era * 400 + (*m <= 2);
}

static void __fmt_x10(char *buf, size_t len, bool valid, int32_t v)
{
    if (!valid) {
        buf[0] = '\0';  // empty CSV cell
        return;
    }
    snprintf(buf, len, "%s%d.%d", (v < 0) ? "-" : "", (int)((v < 0 ? -v : v) / 10), (int)((v < 0 ? -v : v) % 10));
}

static bool __write(const SDLOG_REC_T *r)
{
    char path[64], line[160], when[24], t[12], h[12], sp[12];
    TUYA_FILE f;
    BOOL_T exists = FALSE;
    int y, mo, d, len;

    if (r->epoch) {
        int64_t local = (int64_t)r->epoch + TZ_OFFSET_MIN * 60;
        int32_t secs = (int32_t)(local % 86400);
        __civil((int32_t)(local / 86400), &y, &mo, &d);
        snprintf(path, sizeof(path), SD_DIR "/%04d-%02d-%02d.csv", y, mo, d);
        snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, (int)(secs / 3600),
                 (int)(secs / 60 % 60), (int)(secs % 60));
    } else {
        snprintf(path, sizeof(path), SD_DIR "/nodate.csv");
        when[0] = '\0';
    }
    __fmt_x10(t, sizeof(t), r->valid, r->temp_x10);
    __fmt_x10(h, sizeof(h), r->valid, r->humi_x10);
    __fmt_x10(sp, sizeof(sp), true, r->setpoint_x10);
    len = snprintf(line, sizeof(line), "%s,%u,%u,%s,%s,%s,%s,%d,%s,%d\n", when, (unsigned)r->epoch,
                   (unsigned)r->uptime_s, t, h, r->sensor ? r->sensor : "", sp, r->heating ? 1 : 0,
                   r->alarm ? r->alarm : "", r->motion ? 1 : 0);

    tkl_fs_is_exist(path, &exists);
    f = tkl_fopen(path, "a");
    if (NULL == f) {
        PR_ERR("sd: open %s failed", path);
        return false;
    }
    if (!exists) {
        tkl_fwrite((void *)CSV_HEADER, (int)strlen(CSV_HEADER), f);
        PR_NOTICE("sd: new file %s", path);
    }
    if (tkl_fwrite(line, len, f) != len) {
        PR_ERR("sd: write %s failed", path);
        tkl_fclose(f);
        return false;
    }
    tkl_fclose(f);
    return true;
}

static void __mount(void)
{
    BOOL_T exists = FALSE;

    if (0 != tkl_fs_mount(SD_MOUNT, DEV_SDCARD)) {
        return;
    }
    tkl_fs_is_exist(SD_DIR, &exists);
    if (!exists) {
        tkl_fs_mkdir(SD_DIR);
    }
    sg_mounted = true;
    PR_NOTICE("sd: card mounted, logging to " SD_DIR);
}

static void __sd_task(void *arg)
{
    SYS_TIME_T last_try = 0;
    SDLOG_REC_T r;
    bool have;

    (void)arg;
    for (;;) {
        if (!sg_mounted && (0 == last_try || tal_system_get_millisecond() - last_try >= MOUNT_RETRY_MS)) {
            last_try = tal_system_get_millisecond();
            __mount();
            if (!sg_mounted) {
                PR_DEBUG("sd: no card (retry in %u s)", MOUNT_RETRY_MS / 1000);
            }
        }
        tal_semaphore_wait(sg_sem, 1000);
        if (!sg_mounted) {
            continue;
        }
        for (;;) {
            tal_mutex_lock(sg_mutex);
            have = sg_q_cnt > 0;
            if (have) {
                r = sg_q[sg_q_head];
                sg_q_head = (sg_q_head + 1) % QUEUE_LEN;
                sg_q_cnt--;
            }
            tal_mutex_unlock(sg_mutex);
            if (!have) {
                break;
            }
            sg_ok = __write(&r);
            if (!sg_ok) {
                sg_mounted = false;  // card pulled? mount again
                tkl_fs_unmount(SD_MOUNT);
                break;
            }
        }
    }
}

OPERATE_RET sdlog_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&sg_mutex));
    TUYA_CALL_ERR_RETURN(tal_semaphore_create_init(&sg_sem, 0, 1));

    THREAD_CFG_T cfg = {0};
    cfg.stackDepth = 1024 * 6;
    cfg.priority = THREAD_PRIO_3;
    cfg.thrdname = "sdlog";
    return tal_thread_create_and_start(&sg_thrd, NULL, NULL, __sd_task, NULL, &cfg);
}

void sdlog_add(const SDLOG_REC_T *rec)
{
    if (NULL == sg_mutex) {
        return;
    }
    tal_mutex_lock(sg_mutex);
    if (sg_q_cnt < QUEUE_LEN) {
        sg_q[(sg_q_head + sg_q_cnt) % QUEUE_LEN] = *rec;
        sg_q_cnt++;
    }
    tal_mutex_unlock(sg_mutex);
    tal_semaphore_post(sg_sem);
}

bool sdlog_ok(void)
{
    return sg_mounted && sg_ok;
}
