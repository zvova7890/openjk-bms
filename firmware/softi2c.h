#ifndef SOFTI2C_H
#define SOFTI2C_H

/* Bit-banged I2C master, open drain, ~100 kHz, on any two GPIO pins */

#include <stdint.h>

#include <libopencm3/cm3/dwt.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

/* ~100 kHz: 5 us per half clock */
#define HALF_US 5
/* How long a device may stretch the clock */
#define STRETCH_US 1000

struct Pin
{
	uint32_t port;
	uint16_t bit;
	char name[5];
};


static inline void i2c_delay_us(uint32_t us)
{
	uint32_t start = dwt_read_cycle_counter();
	uint32_t cycles = us * (rcc_ahb_frequency / 1000000);
	while( dwt_read_cycle_counter() - start < cycles );
}


class SoftI2c
{
public:
	SoftI2c(const Pin &scl, const Pin &sda) : m_scl(scl), m_sda(sda) {}

	void open()
	{
		// Open drain, released (high through the bus pull-ups)
		gpio_set(m_scl.port, m_scl.bit);
		gpio_set(m_sda.port, m_sda.bit);
		gpio_set_mode(m_scl.port, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_OPENDRAIN, m_scl.bit);
		gpio_set_mode(m_sda.port, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_OPENDRAIN, m_sda.bit);
		i2c_delay_us(50);
	}

	void close()
	{
		gpio_set_mode(m_scl.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, m_scl.bit);
		gpio_set_mode(m_sda.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, m_sda.bit);
	}

	bool scl_level() const { return gpio_get(m_scl.port, m_scl.bit); }
	bool sda_level() const { return gpio_get(m_sda.port, m_sda.bit); }

	/* Random read: word address, then n bytes. false on no acknowledge */
	bool read(uint8_t addr, uint8_t word, uint8_t *buf, int n)
	{
		bool error = false;
		if( !start() )
			return false;
		if( !write_byte(addr << 1, error) || !write_byte(word, error) ) {
			stop();
			return false;
		}
		// Repeated start
		if( !start() || !write_byte(addr << 1 | 1, error) ) {
			stop();
			return false;
		}
		for( int i = 0; i < n; ++i )
			buf[i] = read_byte(i < n - 1);
		stop();
		return !error;
	}

	/* Write: word address, then n bytes (within one EEPROM page). false on
	 * no acknowledge. The device is busy for a while after it */
	bool write(uint8_t addr, uint8_t word, const uint8_t *buf, int n)
	{
		bool error = false;
		if( !start() )
			return false;
		bool ok = write_byte(addr << 1, error) && write_byte(word, error);
		for( int i = 0; ok && i < n; ++i )
			ok = write_byte(buf[i], error);
		stop();
		return ok && !error;
	}

	/* true when addr acknowledged */
	bool probe(uint8_t addr, bool &bus_error)
	{
		bus_error = false;
		if( !start() ) {
			bus_error = true;
			return false;
		}
		bool ack = write_byte(addr << 1, bus_error);
		stop();
		return ack && !bus_error;
	}

private:
	void scl_low() { gpio_clear(m_scl.port, m_scl.bit); }
	void sda_low() { gpio_clear(m_sda.port, m_sda.bit); }
	void sda_release() { gpio_set(m_sda.port, m_sda.bit); }

	/* Releases SCL and waits for it, a device may hold it (clock stretching) */
	bool scl_release()
	{
		gpio_set(m_scl.port, m_scl.bit);
		for( uint32_t t = 0; t < STRETCH_US; ++t ) {
			if( scl_level() )
				return true;
			i2c_delay_us(1);
		}
		return false;
	}

	bool start()
	{
		sda_release();
		if( !scl_release() || !sda_level() )
			return false;
		i2c_delay_us(HALF_US);
		sda_low();
		i2c_delay_us(HALF_US);
		scl_low();
		i2c_delay_us(HALF_US);
		return true;
	}

	void stop()
	{
		sda_low();
		i2c_delay_us(HALF_US);
		scl_release();
		i2c_delay_us(HALF_US);
		sda_release();
		i2c_delay_us(HALF_US);
	}

	bool write_byte(uint8_t b, bool &bus_error)
	{
		for( int i = 7; i >= 0; --i ) {
			if( b & (1 << i) )
				sda_release();
			else
				sda_low();
			i2c_delay_us(HALF_US);
			if( !scl_release() ) {
				bus_error = true;
				return false;
			}
			i2c_delay_us(HALF_US);
			scl_low();
		}

		// Acknowledge: the device pulls SDA low during the 9th clock
		sda_release();
		i2c_delay_us(HALF_US);
		if( !scl_release() ) {
			bus_error = true;
			return false;
		}
		bool ack = !sda_level();
		i2c_delay_us(HALF_US);
		scl_low();
		i2c_delay_us(HALF_US);
		return ack;
	}

	uint8_t read_byte(bool ack)
	{
		uint8_t b = 0;
		sda_release();
		for( int i = 7; i >= 0; --i ) {
			i2c_delay_us(HALF_US);
			scl_release();
			if( sda_level() )
				b |= 1 << i;
			i2c_delay_us(HALF_US);
			scl_low();
		}
		// Acknowledge every byte but the last
		if( ack )
			sda_low();
		i2c_delay_us(HALF_US);
		scl_release();
		i2c_delay_us(HALF_US);
		scl_low();
		sda_release();
		return b;
	}

	Pin m_scl, m_sda;
};

#endif
