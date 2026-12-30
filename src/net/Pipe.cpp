// PHZ
// 2018-5-15

#include "Pipe.h"
#include "SocketUtil.h"
#include <random>
#include <string>
#include <array>
#if !defined(WIN32) && !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace xop;

Pipe::Pipe()
{

}

Pipe::~Pipe()
{
	Close();
}

bool Pipe::Create()
{
#if defined(WIN32) || defined(_WIN32) 
	TcpSocket rp(socket(AF_INET, SOCK_STREAM, 0)), wp(socket(AF_INET, SOCK_STREAM, 0));
	std::random_device rd;

	pipe_fd_[0] = rp.GetSocket();
	pipe_fd_[1] = wp.GetSocket();
	uint16_t port = 0;
	int again = 5;

	while(again--) {
		port = rd(); 
		if (rp.Bind("127.0.0.1", port)) {
			break;
		}		
	}

	if (again == 0) {
		return false;
	}
    
	if (!rp.Listen(1)) {
		return false;
	}
      
	if (!wp.Connect("127.0.0.1", port)) {
		return false;
	}

	pipe_fd_[0] = rp.Accept();
	if (pipe_fd_[0] < 0) {
		return false;
	}

	SocketUtil::SetNonBlock(pipe_fd_[0]);
	SocketUtil::SetNonBlock(pipe_fd_[1]);
#elif defined(__linux) || defined(__linux__)
	if (pipe2(pipe_fd_, O_NONBLOCK | O_CLOEXEC) < 0) {
		return false;
	}
#else /* macOS/BSD: no pipe2(), emulate with pipe() + fcntl() */
	if (pipe(pipe_fd_) < 0) {
		return false;
	}
	for (int i = 0; i < 2; i++) {
		if (fcntl(pipe_fd_[i], F_SETFL, fcntl(pipe_fd_[i], F_GETFL) | O_NONBLOCK) < 0 ||
		    fcntl(pipe_fd_[i], F_SETFD, FD_CLOEXEC) < 0) {
			Close();
			return false;
		}
	}
#endif
	return true;
}

int Pipe::Write(void *buf, int len)
{
#if defined(WIN32) || defined(_WIN32) 
    return ::send(pipe_fd_[1], (char *)buf, len, 0);
#else /* Not Windows */
    return ::write(pipe_fd_[1], buf, len);
#endif 
}

int Pipe::Read(void *buf, int len)
{
#if defined(WIN32) || defined(_WIN32) 
    return recv(pipe_fd_[0], (char *)buf, len, 0);
#else /* Not Windows */
    return ::read(pipe_fd_[0], buf, len);
#endif 
}

void Pipe::Close()
{
	// TaskScheduler closes the pipe and then the destructor does. The second
	// time must not close the numbers again, they may belong to something else.
	for (int i = 0; i < 2; i++) {
		if (pipe_fd_[i] == INVALID_SOCKET) {
			continue;
		}
#if defined(WIN32) || defined(_WIN32) 
		closesocket(pipe_fd_[i]);
#else /* Not Windows */
		::close(pipe_fd_[i]);
#endif
		pipe_fd_[i] = INVALID_SOCKET;
	}

}
