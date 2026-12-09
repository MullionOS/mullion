# update.spec - the UPDATE module, this project's own, milestone 24.5:
# what the Updates applet in Control Panel asks the updater (update.h).
# 1993 had no updater, so there is no Microsoft interface to reproduce;
# the ordinals are ours.

1   UPDATEGETINFO    pww   word   W16UpdateGetInfo
2   UPDATERELOAD     -     void   W16UpdateReload
3   UPDATECHECKNOW   -     bool   W16UpdateCheckNow
4   UPDATEPROGRESS   -     word   W16UpdateProgress
