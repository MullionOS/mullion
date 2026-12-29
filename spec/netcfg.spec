# netcfg.spec - the NETCFG module, this project's own: what Control
# Panel's Network applet asks the kernel about this computer's name on
# the network. WfW kept the same three in SYSTEM.INI's [network] and set
# them in its own Network applet, whose dialog the applet copies; the
# ordinals are ours.

1   NETCFGGET    pww     word   W16NetCfgGet
2   NETCFGSET    pppp    word   W16NetCfgSet
