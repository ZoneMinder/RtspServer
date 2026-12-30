// Regression tests for the security fixes. Each test fails, or is stopped by
// AddressSanitizer, without its fix. Build and run with tests/run.sh.

#include "xop/RtspServer.h"
#include "xop/RtspConnection.h"
#include "xop/DigestAuthenticator.h"
#include "net/EventLoop.h"
#include "net/Pipe.h"
#include "net/SelectTaskScheduler.h"

#include <poll.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

using namespace xop;

static int failures = 0;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

// Allows a url only when it holds "allow=<stream name>", the way an application
// may let a client see one stream and not another.
class PerStreamAuthenticator : public Authenticator
{
public:
	bool Authenticate(std::shared_ptr<RtspRequest> request) override
	{
		std::string url = request->GetRtspUrl();
		return url.find("/" + request->GetRtspUrlSession() + "?allow=" + request->GetRtspUrlSession()) != std::string::npos;
	}

	size_t GetFailedResponse(std::shared_ptr<RtspRequest> request, std::shared_ptr<char> buf, size_t size) override
	{
		return request->BuildUnauthorizedRes(buf.get(), size);
	}
};

static int Connect(uint16_t port)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = inet_addr("127.0.0.1");
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		perror("connect");
		exit(2);
	}
	return fd;
}

// Reads until the reply holds `until`, the peer closes (adds "<closed>") or
// nothing has come for timeout_ms (adds "<timeout>").
static std::string ReadReply(int fd, const std::string &until = "\r\n\r\n", int timeout_ms = 2000)
{
	std::string reply;
	char buf[4096];
	while (reply.find(until) == std::string::npos) {
		struct pollfd pfd = { fd, POLLIN, 0 };
		if (poll(&pfd, 1, timeout_ms) <= 0) {
			return reply + "<timeout>";
		}
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0) {
			return reply + "<closed>";
		}
		reply.append(buf, n);
	}
	return reply;
}

static std::string Request(int fd, const std::string &text, const std::string &until = "\r\n\r\n")
{
	send(fd, text.data(), text.size(), 0);
	return ReadReply(fd, until);
}

static bool IsOpen(int fd)
{
	return fcntl(fd, F_GETFD) != -1;
}

// Feeds text to a request parser the way a connection does.
static std::shared_ptr<RtspRequest> ParseRequest(const std::string &text)
{
	int fds[2];
	socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	send(fds[1], text.data(), text.size(), 0);
	BufferReader buffer;
	buffer.Read(fds[0]);
	close(fds[0]);
	close(fds[1]);
	auto request = std::make_shared<RtspRequest>();
	request->ParseRequest(&buffer);
	return request;
}

static std::string DescribeText(const std::string &url, const std::string &extra = "")
{
	return "DESCRIBE " + url + " RTSP/1.0\r\nCSeq: 2\r\nAccept: application/sdp\r\n" + extra + "\r\n";
}

static void TestLargeParameterSets()
{
	printf("sprop-parameter-sets longer than the old 512 byte buffer\n");
	std::vector<uint8_t> sps(600, 0x67), pps(300, 0x68), vps(200, 0x40);

	std::unique_ptr<H264Source> h264(H264Source::CreateNew());
	h264->SetSPS(sps.data(), sps.size());
	h264->SetPPS(pps.data(), pps.size());
	std::string attr = h264->GetAttribute();
	CHECK(attr.size() > 1200);
	CHECK(attr.find("sprop-parameter-sets=Z2dn") != std::string::npos);

	std::unique_ptr<H265Source> h265(H265Source::CreateNew());
	h265->SetVPS(vps.data(), vps.size());
	h265->SetSPS(sps.data(), sps.size());
	h265->SetPPS(pps.data(), pps.size());
	attr = h265->GetAttribute();
	CHECK(attr.size() > 1400);
	CHECK(attr.find("sprop-vps=QEBA") != std::string::npos);
}

static void TestShortAndLongFrames()
{
	printf("frames shorter than their header or longer than a packet\n");
	std::unique_ptr<AACSource> aac(AACSource::CreateNew(44100, 2, true));
	uint8_t bytes[4000] = {};
	CHECK(!aac->HandleFrame(channel_1, AVFrame(bytes, 3)));
	CHECK(aac->HandleFrame(channel_1, AVFrame(bytes, 100)));

	std::unique_ptr<AV1Source> av1(AV1Source::CreateNew());
	av1->SetPassthrough("m=video %hu RTP/AVP 96", "a=rtpmap:96 AV1/90000", 96);
	CHECK(!av1->HandleFrame(channel_0, AVFrame(bytes, sizeof(bytes))));
	CHECK(av1->HandleFrame(channel_0, AVFrame(bytes, 1400)));
}

static void TestTcpSocketClosedOnce(EventLoop &loop)
{
	printf("RTP over TCP does not close the RTSP socket\n");
	int fds[2];
	socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	{
		auto conn = std::make_shared<TcpConnection>(loop.GetTaskScheduler().get(), fds[0]);
		auto rtp = std::make_shared<RtpConnection>(conn);
		CHECK(rtp->SetupRtpOverTcp(channel_0, 0, 1));
		CHECK(rtp->SetupRtpOverTcp(channel_1, 2, 3));
		CHECK(rtp->GetRtpSessionId() != 0);
		CHECK(rtp->GetRtpSessionId() != (uint32_t)((size_t)rtp.get()));
		rtp.reset();
		// The connection still owns the socket and has not been destroyed.
		CHECK(IsOpen(fds[0]));
		conn->Disconnect();
		Timer::Sleep(100);
	}
	close(fds[1]);
}

static void TestPipeClosedOnce()
{
	printf("a pipe closed twice leaves other descriptors alone\n");
	Pipe pipe;
	CHECK(pipe.Create());
	int read_fd = pipe.Read();
	pipe.Close();
	// Takes the lowest free number, which is the one the pipe just gave up.
	int other = dup(0);
	CHECK(other == read_fd || IsOpen(other));
	pipe.Close();
	CHECK(IsOpen(other));
	close(other);
}

static void TestSelectDescriptorLimit()
{
#if !defined(__linux) && !defined(__linux__)
	printf("select() scheduler refuses descriptors it cannot hold\n");
	SelectTaskScheduler scheduler;
	ChannelPtr channel(new Channel(FD_SETSIZE + 64));
	channel->EnableReading();
	scheduler.UpdateChannel(channel);
	CHECK(scheduler.HandleEvent(1));
#endif
}

static void TestResponseParser()
{
	printf("pusher response parser stays inside the buffer\n");
	std::string text = "RTSP/1.0 200 OK\r\nCSeq: 1\r\nSession: abc123\r\n\r\nNEXT";
	int fds[2];
	socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	send(fds[1], text.data(), text.size(), 0);
	BufferReader buffer;
	buffer.Read(fds[0]);
	close(fds[0]);
	close(fds[1]);

	RtspResponse response;
	CHECK(response.ParseResponse(&buffer));
	CHECK(response.GetSession() == "abc123");
	CHECK(buffer.ReadableBytes() == 4);
}

static void TestDigestNonces()
{
	printf("digest nonces: one per challenge, none shared\n");
	DigestAuthenticator auth("realm", "user", "secret");
	std::string url = "rtsp://127.0.0.1/live";
	std::shared_ptr<char> buf(new char[4096], std::default_delete<char[]>());

	auto nonce_of = [&]() {
		auth.GetFailedResponse(ParseRequest(DescribeText(url)), buf, 4096);
		std::string reply(buf.get());
		size_t pos = reply.find("nonce=\"") + 7;
		return reply.substr(pos, reply.find('"', pos) - pos);
	};

	std::string first = nonce_of();
	std::string second = nonce_of();
	CHECK(first.size() == 32);
	CHECK(first != second);

	// Another client's challenge must not cancel the first one.
	std::string response = auth.GetResponse(first, "DESCRIBE", url);
	auto good = ParseRequest(DescribeText(url, "Authorization: Digest username=\"user\", response=\"" + response + "\"\r\n"));
	CHECK(auth.Authenticate(good));

	auto bad = ParseRequest(DescribeText(url, "Authorization: Digest username=\"user\", response=\"" + std::string(32, '0') + "\"\r\n"));
	CHECK(!auth.Authenticate(bad));
	CHECK(!auth.Authenticate(ParseRequest(DescribeText(url))));

	// A nonce that was never issued is refused.
	std::string forged = auth.GetResponse(std::string(32, 'a'), "DESCRIBE", url);
	CHECK(!auth.Authenticate(ParseRequest(DescribeText(url, "Authorization: Digest response=\"" + forged + "\"\r\n"))));
}

static void TestServer(EventLoop &loop)
{
	std::shared_ptr<RtspServer> server = RtspServer::Create(&loop);
	uint16_t port = 0;
	for (int n = 0; n < 50 && port == 0; n++) {
		uint16_t candidate = 20000 + (getpid() * 7 + n * 13) % 20000;
		if (server->Start("127.0.0.1", candidate)) {
			port = candidate;
		}
	}
	if (port == 0) {
		printf("could not listen\n");
		exit(2);
	}

	server->SetAuthenticator(std::make_shared<PerStreamAuthenticator>());

	std::vector<uint8_t> sps(600, 0x67), pps(300, 0x68);
	for (const char *name : { "one", "two" }) {
		MediaSession *session = MediaSession::CreateNew(name);
		H264Source *source = H264Source::CreateNew();
		source->SetSPS(sps.data(), sps.size());
		source->SetPPS(pps.data(), pps.size());
		session->AddSource(channel_0, source);
		server->AddSession(session);
	}

	std::string base = "rtsp://127.0.0.1:" + std::to_string(port) + "/";
	std::string reply;

	printf("DESCRIBE with large parameter sets\n");
	{
		int fd = Connect(port);
		reply = Request(fd, DescribeText(base + "one?allow=one"), "a=control:track0\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		CHECK(reply.find("sprop-parameter-sets=") != std::string::npos);
		close(fd);
	}

	printf("a second DESCRIBE is checked again\n");
	{
		int fd = Connect(port);
		reply = Request(fd, DescribeText(base + "one?allow=one"), "a=control:track0\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		// Allowed for stream one only. The connection passed once already.
		reply = Request(fd, DescribeText(base + "two?allow=one"));
		CHECK(reply.find("RTSP/1.0 401") == 0);
		reply = Request(fd, DescribeText(base + "two"));
		CHECK(reply.find("RTSP/1.0 401") == 0);
		close(fd);
	}

	printf("moving to another stream leaves the first\n");
	{
		int fd = Connect(port);
		Request(fd, DescribeText(base + "one?allow=one"), "a=control:track0\r\n");
		reply = Request(fd, "SETUP " + base + "one/track0 RTSP/1.0\r\nCSeq: 3\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		CHECK(reply.find("Session: 0\r\n") == std::string::npos);
		reply = Request(fd, DescribeText(base + "two?allow=two"), "a=control:track0\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		// The track set up for the first stream is gone, so this is a first SETUP.
		reply = Request(fd, "SETUP " + base + "two/track0 RTSP/1.0\r\nCSeq: 5\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		close(fd);
	}

	printf("a track is set up once, over UDP or TCP\n");
	for (const char *transport : { "RTP/AVP;unicast;client_port=40000-40001", "RTP/AVP/TCP;unicast;interleaved=0-1" }) {
		int fd = Connect(port);
		Request(fd, DescribeText(base + "one?allow=one"), "a=control:track0\r\n");
		std::string setup = "SETUP " + base + "one/track0 RTSP/1.0\r\nCSeq: 3\r\nTransport: " + transport + "\r\n\r\n";
		CHECK(Request(fd, setup).find("RTSP/1.0 200 OK") == 0);
		CHECK(Request(fd, setup).find("RTSP/1.0 500") == 0);
		reply = Request(fd, "PLAY " + base + "one RTSP/1.0\r\nCSeq: 4\r\nSession: 1\r\n\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		close(fd);
	}

	printf("interleaved packet with a length byte over 127, then a request\n");
	{
		int fd = Connect(port);
		std::string packet("$\x01\x00\x90", 4);
		packet += std::string(0x90, 'x');
		reply = Request(fd, packet + "OPTIONS " + base + "one RTSP/1.0\r\nCSeq: 9\r\n\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		CHECK(reply.find("CSeq: 9") != std::string::npos);
		close(fd);
	}

	printf("requests from the earlier advisories\n");
	{
		int fd = Connect(port);
		reply = Request(fd, DescribeText(base + "one", "Authorization: Digest response=\"abc\r\n"));
		CHECK(reply.find("RTSP/1.0 401") == 0);
		close(fd);

		fd = Connect(port);
		reply = Request(fd, "OPTIONS " + base + std::string(3000, 'a') + " RTSP/1.0\r\nCSeq: 1\r\n\r\n");
		CHECK(reply == "<closed>");
		close(fd);

		fd = Connect(port);
		reply = Request(fd, std::string(600, 'A') + " " + base + "one RTSP/1.0\r\nCSeq: 1\r\n\r\n");
		CHECK(reply == "<closed>");
		close(fd);
	}

	printf("connection limit\n");
	{
		Timer::Sleep(300); // let the connections above go
		server->SetMaxConnections(2);
		int a = Connect(port), b = Connect(port);
		CHECK(Request(a, "OPTIONS " + base + "one RTSP/1.0\r\nCSeq: 1\r\n\r\n").find("200 OK") != std::string::npos);
		CHECK(Request(b, "OPTIONS " + base + "one RTSP/1.0\r\nCSeq: 1\r\n\r\n").find("200 OK") != std::string::npos);
		int c = Connect(port);
		CHECK(ReadReply(c) == "<closed>");
		close(a);
		close(b);
		close(c);
		server->SetMaxConnections(512);
	}

	printf("a connection that never reaches a stream is closed\n");
	{
		server->SetHandshakeTimeout(300);
		int idle = Connect(port);
		int playing = Connect(port);
		reply = Request(playing, DescribeText(base + "one?allow=one"), "a=control:track0\r\n");
		CHECK(reply.find("RTSP/1.0 200 OK") == 0);
		CHECK(ReadReply(idle, "\r\n\r\n", 3000) == "<closed>");
		// The one that has a stream stays.
		reply = Request(playing, "OPTIONS " + base + "one RTSP/1.0\r\nCSeq: 7\r\n\r\n");
		CHECK(reply.find("CSeq: 7") != std::string::npos);
		close(idle);
		close(playing);
	}

	Timer::Sleep(200);
	server->Stop();
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, nullptr, _IONBF, 0);

	// With an argument, runs only the test of that name.
	std::string only = (argc > 1) ? argv[1] : "";
	auto wanted = [&](const char *name) { return only.empty() || only == name; };

	if (wanted("parameter-sets")) TestLargeParameterSets();
	if (wanted("frames")) TestShortAndLongFrames();
	if (wanted("pipe")) TestPipeClosedOnce();
	if (wanted("select")) TestSelectDescriptorLimit();
	if (wanted("response")) TestResponseParser();
	if (wanted("digest")) TestDigestNonces();

	{
		EventLoop loop;
		if (wanted("tcp-socket")) TestTcpSocketClosedOnce(loop);
		if (wanted("server")) TestServer(loop);
	}

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all passed\n");
	return 0;
}
