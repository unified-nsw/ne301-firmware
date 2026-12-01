/* SiteSentry fork, host tests only: lwIP's name lookup is the computer's own. */
#include <netdb.h>
#define lwip_gethostbyname gethostbyname
