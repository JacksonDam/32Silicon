// needs: second
extern int middle_value(void);
int outer_value(void) { return middle_value() + 1; }
