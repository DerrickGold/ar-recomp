#include "app/settings.h"
#include "diorama/diorama.h"

Settings g_settings = {
    .rando_enemy_hp = 100,
    .rando_enemy_atk = 100,
    .audio_dialog_blip = true,
};

bool Diorama_ModeIsOn(void) { return false; }
bool Sim3D_ChurchIsOn(void) { return false; }
SimRenderFeatureMask Settings_Sim3DRequestedFeatures(void) { return 0; }
int Settings_VisibleWidth(void) { return 256; }
int Settings_ExtendedAspectX(void) { return 0; }
int Settings_ExtendedAspectY(void) { return 0; }
bool Settings_IgnoreAspectRatio(void) { return false; }

const char *Settings_LocalizationPackPath(int content) {
  (void)content;
  return NULL;
}

void Settings_SetDeathHeimHost(const SettingsDeathHeimHost *host) {
  (void)host;
}
