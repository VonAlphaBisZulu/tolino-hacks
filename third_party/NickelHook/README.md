NickelHook by Patrick Gaskin (MIT), from https://github.com/pgaskin/NickelHook
at commit bcd90ba94d90d22562fb64ef2920ed3323c1dae5.

One local change in `nh.c`: hooks also accept `STB_WEAK` symbols, because
firmware 5 (Qt 6) exports `Ui_*` functions as weak.
