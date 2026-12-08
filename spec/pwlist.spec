# pwlist.spec - the PWLIST module, this project's own, milestone 27:
# what the Passwords applet in Control Panel asks the password list
# (pwl.h). WfW's own password lists were managed by its network
# software, which this project does not reproduce; the ordinals are ours.

1   PWLGETSTATE      -     word   W16PwlGetState
2   PWLCOUNT         -     word   W16PwlCount
3   PWLCHANGE        pp    word   W16PwlChange
4   PWLCREATE        p     word   W16PwlCreate
5   PWLDELETE        -     bool   W16PwlDelete
