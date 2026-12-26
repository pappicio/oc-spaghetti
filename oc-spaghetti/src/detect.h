/* oc-spaghetti - PrintGuard model runner. SPDX-License-Identifier: AGPL-3.0-only */
#ifndef OC_DETECT_H
#define OC_DETECT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double score;      /* 0..1, highest tile; -1 if not scored */
    double tile[8];    /* best tile as a quad tl,tr,br,bl (x,y in % of the frame) */
    int tiles, width, height;
    double decode_ms, infer_ms;
} DetResult;

int det_load(const char *models_dir, int light); /* 0 ok; no-op if the same model is loaded */
void det_unload(void);
int det_loaded(void);                            /* 0 none, 1 standard, 2 light */
/* quad = tl,tr,br,bl corners (x,y in % of the frame). 0 ok, <0 error (-2 bad JPEG). */
int det_score(const unsigned char *jpeg, size_t n, const double quad[8], DetResult *res);

#ifdef __cplusplus
}
#endif
#endif
