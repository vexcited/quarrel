#ifndef QUARREL_LOTTIE_H
#define QUARREL_LOTTIE_H

#include <civue/images.h>

// thorvg for every thread, paired with lottie_term on the main one.
void lottie_init(void);
void lottie_term(void);

// civue's images `decode` for lottie json, what discord's own stickers are.
// one that moves at 60 frames a second plays at 30 before it is drawn
// smaller to fit `max_bytes`. 0 for `max_pixels` keeps its own size.
bool lottie_frames(void *ctx, const void *bytes, size_t len,
                   uint32_t max_pixels, size_t max_bytes, civue_frames *out);

#endif
