#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <memory>
#include <vector>
#include <boost/asio.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>

using boost::asio::ip::tcp;

// convert a string to HTML format
std::string html_escape(const std::string& str){
    std::string res;
    for(char c : str){
        if(c == '<') res += "&lt;"; // lt -> less than
        else if(c == '>') res += "&gt;"; // gt -> greater than
        else if(c == '&') res += "&amp;"; // ampersand
        else if(c == '\'') res += "&apos;"; // Apostrophe
        else if(c == '\n') res += "&NewLine;"; // HTML's newline
        else if(c == '\r') {}  // ignore \r
        else res += c;
    }
    return res;
}

class remoteSession : public std::enable_shared_from_this<remoteSession>{
    public :
        remoteSession(boost::asio::io_context& io, 
                      int id, 
                      const std::string& host,
                      const std::string& port,
                      const std::string& filename
                     ) : id_(id), host_(host), port_(port), resolver_(io), socket_(io), timer_(io){
                        file_.open("test_case/" + filename);
                     };
        void start() {
            do_resolve();
        }
    private : 
        // DNS query
        void do_resolve(){
            auto self = shared_from_this();
            resolver_.async_resolve(host_, port_, 
                [this, self](boost::system::error_code ec, tcp::resolver::results_type endpoints){
                    if (!ec) do_connect(endpoints);
                    else {
                        std::string msg = "resolve error: " + ec.message() + "\n"; 
                        write(STDERR_FILENO, msg.c_str(), msg.length());
                    }
                }
            );
        }

        void do_connect(tcp::resolver::results_type endpoints) {
            auto self = shared_from_this();
            boost::asio::async_connect(socket_, endpoints,
                [this, self](boost::system::error_code ec, tcp::endpoint){
                    if (!ec) do_read();
                    else {
                        std::string msg = "connect error: " + ec.message() + "\n"; 
                        write(STDERR_FILENO, msg.c_str(), msg.length());
                    }
                }
            );
        }

        void print_output(int id, const std::string& str) {
            std::string msg = "<script>document.getElementById('s" + std::to_string(id) + "').innerHTML += '" + html_escape(str) +  "';</script>\n";
            write(STDOUT_FILENO, msg.c_str(), msg.length());
        }

        void print_command(int id, const std::string& cmd) {
            std::string msg = "<script>document.getElementById('s" + std::to_string(id) + "').innerHTML += '<b>" + html_escape(cmd) + "</b>';</script>\n";
            write(STDOUT_FILENO, msg.c_str(), msg.length());
        }

        void do_read(){
            auto self = shared_from_this();
            // read until %
            boost::asio::async_read_until(socket_, buf_, "% ",
                [this, self](boost::system::error_code ec, std::size_t /*len*/) {
                    if (!ec) {
                        std::istream is(&buf_);
                        std::string str{
                            std::istreambuf_iterator<char>(is),
                            std::istreambuf_iterator<char>()
                        };

                        print_output(id_, str);

                        std::string cmd;
                        if (std::getline(file_, cmd)) {
                            // remove \r
                            if (!cmd.empty() && cmd.back() == '\r')
                                cmd.pop_back();


                            std::string command = cmd + "\n";
                            timer_.expires_from_now(boost::posix_time::seconds(1));
                            timer_.async_wait(
                                [this, self, command](boost::system::error_code ec) {
                                    if (!ec) {
                                        print_command(id_, command);
                                        do_write(command);
                                    }
                                }
                            );
                        }
                    }
                }
            );
        }
        // send cmd
        void do_write(const std::string& cmd) {
            auto self = shared_from_this();
            write_buf_ = cmd;
            boost::asio::async_write(socket_,
                boost::asio::buffer(write_buf_),
                [this, self](boost::system::error_code ec, std::size_t /*len*/) {
                    if (!ec) do_read();
                }
            );
        }

        int id_;
        std::string host_;
        std::string port_;
        tcp::resolver resolver_;
        tcp::socket socket_;
        boost::asio::deadline_timer timer_;
        boost::asio::streambuf buf_;
        std::ifstream file_;
        std::string write_buf_;
};

struct Info {
    std::string host, port, file;
};

std::vector<Info> parse_query(const std::string query){
    std::vector<Info> res(5);

    std::istringstream is(query);
    std::string token;

    while(std::getline(is, token, '&')){
        std::size_t eq = token.find('=');
        if (eq == std::string::npos) continue;

        std::string key = token.substr(0, eq);
        std::string val = token.substr(eq + 1);

        if (key.size() < 2) continue;
        char type = key[0];   // h/p/f
        int idx  = key[1] - '0';  // 0~4

        if (idx < 0 || idx > 4) continue;

        if(type == 'h') res[idx].host = val;
        else if(type == 'p') res[idx].port = val;
        else if(type == 'f') res[idx].file = val;
    }

    return res;
}

int main(){
    std::string query = getenv("QUERY_STRING") ? getenv("QUERY_STRING") : "";
    std::vector<Info> sessions = parse_query(query);

    std::cout << "Content-type: text/html\r\n\r\n";
    std::cout << R"(<!DOCTYPE html>
                <html lang="en">
                <head>
                <meta charset="UTF-8"/>
                <title>NP Project 3 Console</title>
                <link rel="stylesheet"
                    href="https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css"/>
                <link href="https://fonts.googleapis.com/css?family=Source+Code+Pro" rel="stylesheet"/>
                <style>
                    * { font-family: 'Source Code Pro', monospace; font-size: 1rem !important; }
                    body { background-color: #212529; }
                    pre { color: #cccccc; }
                    b   { color: #01b468; }
                </style>
                </head>
                <body>
                <table class="table table-dark table-bordered">
                )";

    std::cout << "<thead><tr>";
    int id = 0;
    for(auto& s : sessions){
        if(s.host.empty()) continue;
        std::cout << "<th scope=\"col\">" << s.host << ":" << s.port << "</th>";
    }
    std::cout << "</tr></thead>\n";

    std::cout << "<tbody><tr>";
    id = 0;
    for(auto& s : sessions){
        if(s.host.empty()) continue;
        std::cout << "<td><pre id=\"s" << id++ << "\" class=\"mb-0\"></pre></td>";
    }
    std::cout << "</tr></tbody>\n";

    std::cout << "</table></body></html>\n";
    std::cout.flush();

    boost::asio::io_context io;
    id = 0;
    for (auto s : sessions) {
        if (s.host.empty()) continue;
        std::make_shared<remoteSession>(
            io, id++,
            s.host,
            s.port,
            s.file
        )->start();
    }

    io.run();
    return 0;
}