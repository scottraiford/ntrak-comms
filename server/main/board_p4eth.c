#include "board.h"

// The P4-ETH needs nothing set up before the network: the Ethernet driver
// (net_eth.c) resets and configures the PHY itself.
void board_init(void) {}
