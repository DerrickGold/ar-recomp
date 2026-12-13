#pragma once

#include <stdbool.h>

#include "constants.h"

bool ActRaiserDs_MountFatSave(const char *launch_path,
                             char native[kHostPathCapacity], char ini[kHostPathCapacity]);
void ActRaiserDs_BindFatSave(void);
