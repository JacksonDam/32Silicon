// needs: first
extern int inner_value(void);
int same_name(void) { return 2; }
int middle_value(void) { return inner_value() + 1; }
