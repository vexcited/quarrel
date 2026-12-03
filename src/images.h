#ifndef QUARREL_IMAGES_H
#define QUARREL_IMAGES_H

#include <civue/images.h>

/* ========================================================================== */
/* civue's images fetched through http, for avatars, icons, emoji and         */
/* attachments, kept on disk under the user's caches. main thread only.       */
/*                                                                            */
/*   civue_image_info avatar = civue_images_get(images, ui, url, 80);         */
/* ========================================================================== */

// one for the app, which also draws discord's lottie stickers.
civue_images *images_new(void);
// before http_shutdown.
void images_free(civue_images *im);

#endif
