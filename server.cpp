#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace std;

static volatile sig_atomic_t g_sighup = 0;
static volatile sig_atomic_t g_stop = 0;

static void on_sighup(int) { g_sighup = 1; }
static void on_stop(int) { g_stop = 1; }

static bool install_handler(int signo, void (*handler)(int))
{
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_handler = handler;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;
  if (sigaction(signo, &action, nullptr) == -1)
  {
    perror("sigaction");
    return false;
  }
  return true;
}

class Fd
{
public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&& other) noexcept : fd_(other.release()) {}
  Fd& operator=(Fd&& other) noexcept
  {
    if (this != &other)
      reset(other.release());
    return *this;
  }
  ~Fd() { reset(); }

  int get() const { return fd_; }
  bool valid() const { return fd_ != -1; }
  int release()
  {
    int fd = fd_;
    fd_ = -1;
    return fd;
  }
  void reset(int fd = -1)
  {
    if (fd_ != -1)
      ::close(fd_);
    fd_ = fd;
  }

private:
  int fd_ = -1;
};

static bool prepare_fd(int fd)
{
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags == -1 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1)
    return false;
  int fdflags = fcntl(fd, F_GETFD, 0);
  if (fdflags == -1 || fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) == -1)
    return false;
  return true;
}

static Fd create_server(unsigned short port)
{
  Fd server(socket(AF_INET, SOCK_STREAM, 0));
  if (!server.valid())
  {
    perror("socket");
    return Fd();
  }

  int on = 1;
  if (setsockopt(server.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) == -1)
  {
    perror("setsockopt(SO_REUSEADDR)");
    return Fd();
  }
  if (!prepare_fd(server.get()))
  {
    perror("fcntl");
    return Fd();
  }

  struct sockaddr_in address;
  memset(&address, 0, sizeof address);
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(port);

  if (::bind(server.get(), reinterpret_cast<struct sockaddr*>(&address),
             sizeof address) == -1)
  {
    perror("bind");
    return Fd();
  }
  if (listen(server.get(), SOMAXCONN) == -1)
  {
    perror("listen");
    return Fd();
  }
  return server;
}

static void accept_clients(int server_fd, Fd& client)
{
  for (;;)
  {
    Fd incoming(accept(server_fd, nullptr, nullptr));
    if (!incoming.valid())
    {
      if (errno == EINTR || errno == ECONNABORTED)
        continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK)
        perror("accept");
      return;
    }
    if (!prepare_fd(incoming.get()))
    {
      perror("fcntl");
      continue;
    }

    cout << "Новое подключение (fd " << incoming.get() << ")" << endl;

    if (client.valid())
      cout << "  клиент уже есть — новое соединение закрыто" << endl;
    else
      client = std::move(incoming);
  }
}

static void handle_client(Fd& client)
{
  char buffer[4096];
  ssize_t received = recv(client.get(), buffer, sizeof buffer, 0);

  if (received > 0)
  {
    cout << "Получено байтов: " << received << endl;
  }
  else if (received == 0)
  {
    cout << "Клиент закрыл соединение" << endl;
    client.reset();
  }
  else if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
  {
  }
  else
  {
    perror("recv");
    client.reset();
  }
}

static int run(unsigned short port, const sigset_t& original_mask)
{
  Fd server = create_server(port);
  if (!server.valid())
    return EXIT_FAILURE;
  if (server.get() >= FD_SETSIZE)
  {
    cerr << "дескриптор вне диапазона FD_SETSIZE" << endl;
    return EXIT_FAILURE;
  }
  Fd client;

  cout << "PID " << getpid() << ", порт " << port
       << ". SIGHUP — уведомление, SIGINT/SIGTERM — завершение." << endl;

  int result = EXIT_SUCCESS;
  while (!g_stop)
  {
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(server.get(), &read_fds);
    int max_fd = server.get();
    if (client.valid())
    {
      FD_SET(client.get(), &read_fds);
      max_fd = max(max_fd, client.get());
    }

    int ready = pselect(max_fd + 1, &read_fds, nullptr, nullptr,
                        nullptr, &original_mask);

    if (ready == -1 && errno != EINTR)
    {
      perror("pselect");
      result = EXIT_FAILURE;
      break;
    }

    if (g_sighup)
    {
      g_sighup = 0;
      cout << "Получен сигнал SIGHUP" << endl;
    }
    if (g_stop)
      break;

    if (ready <= 0)
      continue;

    if (FD_ISSET(server.get(), &read_fds))
      accept_clients(server.get(), client);
    if (client.valid() && FD_ISSET(client.get(), &read_fds))
      handle_client(client);
  }

  cout << "Завершение работы" << endl;
  return result;
}

int main(int argc, char** argv)
{
  unsigned short port = 5000;
  if (argc > 1)
  {
    char* end = nullptr;
    long value = strtol(argv[1], &end, 10);
    if (*argv[1] == '\0' || *end != '\0' || value < 1 || value > 65535)
    {
      cerr << "Использование: " << argv[0] << " [порт 1-65535]" << endl;
      return EXIT_FAILURE;
    }
    port = static_cast<unsigned short>(value);
  }

  if (!install_handler(SIGHUP, on_sighup) ||
      !install_handler(SIGINT, on_stop) ||
      !install_handler(SIGTERM, on_stop))
    return EXIT_FAILURE;

  sigset_t blocked_mask, original_mask;
  sigemptyset(&blocked_mask);
  sigaddset(&blocked_mask, SIGHUP);
  sigaddset(&blocked_mask, SIGINT);
  sigaddset(&blocked_mask, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &blocked_mask, &original_mask) == -1)
  {
    perror("sigprocmask");
    return EXIT_FAILURE;
  }

  int result = run(port, original_mask);

  sigprocmask(SIG_SETMASK, &original_mask, nullptr);
  return result;
}
