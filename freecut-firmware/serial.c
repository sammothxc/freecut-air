/*
  serial.c - Low level functions for sending and recieving bytes via the serial port
  Part of Grbl v0.9

  Copyright (c) 2012-2014 Sungeun K. Jeon

  Grbl is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Grbl is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with Grbl.  If not, see <http://www.gnu.org/licenses/>.
*/
/*
  This file is based on work from Grbl v0.8, distributed under the
  terms of the MIT-license. See COPYING for more details.
    Copyright (c) 2009-2011 Simen Svale Skogsrud
    Copyright (c) 2011-2012 Sungeun K. Jeon

  Freecut Air: extended to two ports. UART1 goes to the FTDI USB chip, UART0
  (PE0/PE1, the ISP PDI/PDO pins on J5) to the ESP32 WiFi bridge. Output goes
  to both; input is taken from one port at a time (see serial_read).
*/

#include <avr/interrupt.h>
#include "serial.h"

struct port {
  uint8_t rx_buffer[RX_BUFFER_SIZE];
  volatile uint8_t rx_head;
  volatile uint8_t rx_tail;
  uint8_t tx_buffer[TX_BUFFER_SIZE];
  volatile uint8_t tx_head;
  volatile uint8_t tx_tail;
#ifdef ENABLE_XONXOFF
  volatile uint8_t flow_ctrl;
#endif
  volatile uint8_t *ucsra, *ucsrb, *ubrrh, *ubrrl, *udr;
};

// Bit positions in UCSRnA/UCSRnB are the same for both USARTs, so the
// USART0 names are used for either.
static struct port ports[SERIAL_PORTS] = {
  [SERIAL_USB]  = { .ucsra = &UCSR1A, .ucsrb = &UCSR1B, .ubrrh = &UBRR1H, .ubrrl = &UBRR1L, .udr = &UDR1 },
  [SERIAL_WIFI] = { .ucsra = &UCSR0A, .ucsrb = &UCSR0B, .ubrrh = &UBRR0H, .ubrrl = &UBRR0L, .udr = &UDR0 },
};

// The port input is currently taken from, and how long (in serial_tick()
// calls) it has gone without delivering a byte.
static uint8_t active = SERIAL_USB;
static volatile uint8_t active_idle = 0;


static uint8_t rx_count(struct port *p)
{
  uint8_t rtail = p->rx_tail;
  if (p->rx_head >= rtail) { return(p->rx_head-rtail); }
  return (RX_BUFFER_SIZE - (rtail-p->rx_head));
}

static uint8_t tx_count(struct port *p)
{
  uint8_t ttail = p->tx_tail;
  if (p->tx_head >= ttail) { return(p->tx_head-ttail); }
  return (TX_BUFFER_SIZE - (ttail-p->tx_head));
}

uint8_t serial_get_rx_buffer_count() { return rx_count(&ports[active]); }
uint8_t serial_get_tx_buffer_count() { return tx_count(&ports[SERIAL_USB]); }


void serial_init()
{
  for (uint8_t i = 0; i < SERIAL_PORTS; i++) {
    struct port *p = &ports[i];
    // Set baud rate
    #if BAUD_RATE < 57600
      uint16_t ubrr = ((F_CPU / (8L * BAUD_RATE)) - 1)/2 ;
      *p->ucsra &= ~(1 << U2X0);
    #else
      uint16_t ubrr = ((F_CPU / (4L * BAUD_RATE)) - 1)/2;
      *p->ucsra |= (1 << U2X0);  // baud doubler on for high baud rates, i.e. 115200
    #endif
    *p->ubrrh = ubrr >> 8;
    *p->ubrrl = ubrr;
#ifdef ENABLE_XONXOFF
    p->flow_ctrl = XON_SENT;
#endif
    // enable rx, tx and the receive interrupt; defaults to 8N1
    *p->ucsrb |= (1<<RXEN0) | (1<<TXEN0) | (1<<RXCIE0);
  }
}


static void port_write(struct port *p, uint8_t data)
{
  uint8_t next_head = p->tx_head + 1;
  if (next_head == TX_BUFFER_SIZE) { next_head = 0; }

  // Wait until there is space in the buffer
  while (next_head == p->tx_tail) { }

  p->tx_buffer[p->tx_head] = data;
  p->tx_head = next_head;

  // Enable Data Register Empty Interrupt to make sure tx-streaming is running
  *p->ucsrb |= (1 << UDRIE0);
}

// Writes one byte to both ports. Called by main program.
void serial_write(uint8_t data)
{
  for (uint8_t i = 0; i < SERIAL_PORTS; i++) port_write(&ports[i], data);
}


static void on_tx_ready(struct port *p)
{
  uint8_t tail = p->tx_tail;

  #ifdef ENABLE_XONXOFF
    if (p->flow_ctrl == SEND_XOFF) {
      *p->udr = XOFF_CHAR;
      p->flow_ctrl = XOFF_SENT;
    } else if (p->flow_ctrl == SEND_XON) {
      *p->udr = XON_CHAR;
      p->flow_ctrl = XON_SENT;
    } else
  #endif
  if (tail != p->tx_head) {
    *p->udr = p->tx_buffer[tail];
    tail++;
    if (tail == TX_BUFFER_SIZE) { tail = 0; }
    p->tx_tail = tail;
  }

  // Turn off Data Register Empty Interrupt to stop tx-streaming if this concludes the transfer
  if (tail == p->tx_head) { *p->ucsrb &= ~(1 << UDRIE0); }
}

ISR(USART1_UDRE_vect) { on_tx_ready(&ports[SERIAL_USB]); }
ISR(USART0_UDRE_vect) { on_tx_ready(&ports[SERIAL_WIFI]); }


static uint8_t port_read(struct port *p)
{
  uint8_t tail = p->rx_tail;
  if (p->rx_head == tail) {
    return SERIAL_NO_DATA;
  }
  uint8_t data = p->rx_buffer[tail];
  tail++;
  if (tail == RX_BUFFER_SIZE) { tail = 0; }
  p->rx_tail = tail;

  #ifdef ENABLE_XONXOFF
    if ((rx_count(p) < RX_BUFFER_LOW) && p->flow_ctrl == XOFF_SENT) {
      p->flow_ctrl = SEND_XON;
      *p->ucsrb |= (1 << UDRIE0); // Force TX
    }
  #endif
  return data;
}

// Fetches the next input byte. Input comes from one port at a time so two
// senders can't interleave their jobs: another port is only switched to once
// the active one has been quiet for SERIAL_SWITCH_TICKS. Meanwhile the waiting
// port's buffer fills and XOFF holds its sender off.
uint8_t serial_read()
{
  struct port *p = &ports[active];
  if (p->rx_head != p->rx_tail) {
    active_idle = 0;
    return port_read(p);
  }
  if (active_idle >= SERIAL_SWITCH_TICKS) {
    for (uint8_t i = 0; i < SERIAL_PORTS; i++) {
      if (i != active && ports[i].rx_head != ports[i].rx_tail) {
        active = i;
        active_idle = 0;
        return port_read(&ports[i]);
      }
    }
  }
  return SERIAL_NO_DATA;
}

// Called at 25 Hz from the main loop.
void serial_tick(void)
{
  if (active_idle < 255) active_idle++;
}


static void on_rx(struct port *p)
{
  uint8_t data = *p->udr;
  uint8_t next_head = p->rx_head + 1;
  if (next_head == RX_BUFFER_SIZE) { next_head = 0; }

  // Write data to buffer unless it is full.
  if (next_head != p->rx_tail) {
    p->rx_buffer[p->rx_head] = data;
    p->rx_head = next_head;

    #ifdef ENABLE_XONXOFF
      if ((rx_count(p) >= RX_BUFFER_FULL) && p->flow_ctrl == XON_SENT) {
        p->flow_ctrl = SEND_XOFF;
        *p->ucsrb |= (1 << UDRIE0); // Force TX
      }
    #endif
    //TODO: else alarm on overflow?
  }
}

ISR(USART1_RX_vect) { on_rx(&ports[SERIAL_USB]); }
ISR(USART0_RX_vect) { on_rx(&ports[SERIAL_WIFI]); }


void serial_reset_read_buffer()
{
  for (uint8_t i = 0; i < SERIAL_PORTS; i++) {
    ports[i].rx_tail = ports[i].rx_head;
    #ifdef ENABLE_XONXOFF
      ports[i].flow_ctrl = XON_SENT;
    #endif
  }
}
