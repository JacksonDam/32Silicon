#pragma once

#include "mgl.h"

/* Memory that nothing was written to for a second goes back. Called when a command buffer is on its way. */
void mgl_stream_trim(struct mgl_ctx *ctx);
