/* ruby, python: the commands of Snow Leopard's Ruby and Python frameworks for scripts of Xcode 3 (copystrings is
   Ruby 1.8) in the 32-bit PowerPC subsystem; its imported files have the frameworks but not the commands. PowerPC code.
 */
#ifdef RUBY
extern void ruby_init(void), ruby_options(int, char **), ruby_run(void);

int main(int c, char **v) {
    ruby_init();
    ruby_options(c, v);
    ruby_run();
    return 0;
}
#else
extern int Py_Main(int, char **);

int main(int c, char **v) {
    return Py_Main(c, v);
}
#endif
