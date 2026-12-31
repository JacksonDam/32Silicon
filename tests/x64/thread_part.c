_Thread_local long in_library = 7;
_Thread_local char library_text[40] = "text";
long library_adds(long by) { return in_library += by; }
long *library_place(void) { return &in_library; }
