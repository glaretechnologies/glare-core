/*=====================================================================
TestSocket.h
------------
Copyright Glare Technologies Limited 2020 -
=====================================================================*/
#pragma once


#include "SocketInterface.h"
#include <vector>
#include <list>
#include "../utils/Platform.h"
class FractionListener;


/*=====================================================================
TestSocket
----------

=====================================================================*/
class TestSocket final : public SocketInterface
{
public:
	TestSocket();

	// Read 1 or more bytes from the socket, up to a maximum of max_num_bytes.  Returns number of bytes read.
	// Returns zero if connection was closed gracefully
	virtual size_t readSomeBytes(void* buffer, size_t max_num_bytes) override;


	virtual void startGracefulShutdown() override {}
	virtual void shutdownAndInterruptBlockingCalls() override {}
	virtual void shutdownAndClose() override {}
	virtual void waitForGracefulDisconnect() override {}

	virtual void setNoDelayEnabled(bool /*enabled*/) override {} // NoDelay option is off by default.
	virtual void enableTCPKeepAlive(float /*period*/) override {}
	virtual void setAddressReuseEnabled(bool /*enabled*/) override {}
	virtual void setTimeout(double /*timeout_s*/) override {}

	virtual IPAddress getOtherEndIPAddress() const override { return IPAddress(); }
	virtual int getOtherEndPort() const override { return 0; }

	// Enable TCP Keep-alive, and set the period between keep-alive messages to 'period' seconds.
	//void enableTCPKeepAlive(float period);

	virtual bool readable(double /*timeout_s*/) override { return true; }
	virtual bool readable(EventFD& /*event_fd*/) override { return true; } // Block until either the socket is readable or the event_fd is signalled (becomes readable).
	// Returns true if the socket was readable, false if the event_fd was signalled.


	// Determines if bytes are reordered into network byte order in readInt32(), writeInt32() etc..
	// Network byte order is enabled by default.
	void setUseNetworkByteOrder(bool use_network_byte_order_) { use_network_byte_order = use_network_byte_order_; }
	bool getUseNetworkByteOrder() const { return use_network_byte_order; }


	//------------------------ InStream ---------------------------------
	virtual int32 readInt32() override;
	virtual uint32 readUInt32() override;
	virtual void readData(void* buf, size_t num_bytes) override;
	virtual bool endOfStream() override;
	//------------------------------------------------------------------

	//------------------------ OutStream --------------------------------
	virtual void writeInt32(int32 x) override;
	virtual void writeUInt32(uint32 x) override;
	virtual void writeData(const void* data, size_t num_bytes) override;
	//------------------------------------------------------------------

	static void test();

	// A queue of buffers
	std::list<std::vector<uint8> > buffers;
	size_t read_i;

	std::vector<std::vector<uint8> > dest_buffers; // write methods write to these buffers.

private:
	void readTo(void* buffer, size_t numbytes);
	void readTo(void* buffer, size_t numbytes, FractionListener* frac);

	bool use_network_byte_order;
};


typedef Reference<TestSocket> TestSocketRef;
