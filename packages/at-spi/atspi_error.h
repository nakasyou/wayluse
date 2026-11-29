#ifndef ATSPI_ERROR_H
#define ATSPI_ERROR_H

/* Shared AT-SPI error codes. Callers match on the code, never on
 * message text. */

typedef enum atspi_err {
	ATSPI_OK = 0,
	ATSPI_ERR_UNAVAILABLE,
	ATSPI_ERR_TIMEOUT,
	ATSPI_ERR_NOT_FOUND,
	ATSPI_ERR_ACTION_FAILED,
	ATSPI_ERR_INVALID_INPUT,
	ATSPI_ERR_NOMEM
} atspi_err_t;

/* Short code name, e.g. "unavailable". Never NULL. */
const char *atspi_err_name(atspi_err_t err);

/* Human-readable default message. Never NULL. */
const char *atspi_err_message(atspi_err_t err);

#endif
