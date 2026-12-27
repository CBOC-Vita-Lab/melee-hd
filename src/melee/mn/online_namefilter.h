/* Text filter for names, room names and chat typed on the online screens.
 * A port of Galaxy's name filter (the same list, folded as it sounds: look-alike letters, separators and repeats ignored).
 * Returns 0 when the text is fine, 1 when it is filtered, 2 when it impersonates staff / the platform. */
#ifndef ONLINE_NAMEFILTER_H
#define ONLINE_NAMEFILTER_H
int oc_text_filter(const char* utf8);
#endif
