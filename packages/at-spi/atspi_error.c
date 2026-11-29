#include "atspi_error.h"

const char *atspi_err_name(atspi_err_t err)
{
	switch (err) {
	case ATSPI_OK:
		return "ok";
	case ATSPI_ERR_UNAVAILABLE:
		return "unavailable";
	case ATSPI_ERR_TIMEOUT:
		return "timeout";
	case ATSPI_ERR_NOT_FOUND:
		return "not-found";
	case ATSPI_ERR_ACTION_FAILED:
		return "action-failed";
	case ATSPI_ERR_INVALID_INPUT:
		return "invalid-input";
	case ATSPI_ERR_NOMEM:
		return "nomem";
	default:
		return "unknown";
	}
}

const char *atspi_err_message(atspi_err_t err)
{
	switch (err) {
	case ATSPI_OK:
		return "ok";
	case ATSPI_ERR_UNAVAILABLE:
		return "AT-SPI is not available: no D-Bus backend is configured yet";
	case ATSPI_ERR_TIMEOUT:
		return "AT-SPI request timed out";
	case ATSPI_ERR_NOT_FOUND:
		return "AT-SPI node not found";
	case ATSPI_ERR_ACTION_FAILED:
		return "AT-SPI action failed";
	case ATSPI_ERR_INVALID_INPUT:
		return "invalid AT-SPI input";
	case ATSPI_ERR_NOMEM:
		return "out of memory";
	default:
		return "unknown AT-SPI error";
	}
}
