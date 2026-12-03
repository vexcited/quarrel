#ifndef QUARREL_VIDEOS_H
#define QUARREL_VIDEOS_H

#include <civue/video.h>

// the bytes of an http video read through cilent rather than the system's own
// client, for civue_video_options.source.
const civue_video_source *videos_source(void);

#endif
