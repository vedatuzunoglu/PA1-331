/*
    Original author of the starter code
    Tanzir Ahmed
    Department of Computer Science & Engineering
    Texas A&M University
    Date: 2/8/20

    Student: Vedat Uzunoglu 
	UIN: 432006641
    Date: 09/25/2025
*/
#include "common.h"
#include "FIFORequestChannel.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <algorithm>

using std::string;

// options i parse from CLI so i keep things tidy
struct Options {
    int  bufcap = MAX_MESSAGE;  // buffer cap for server
    int  person = 1;            // patient id
    int  ecg    = 1;            // ecg number 1 or 2
    double time = 0.0;          // time in seconds

    bool have_time    = false;  // user passed -t
    bool have_person  = false;  // user passed -p
    bool want_newchan = false;  // user passed -c
    string filename;            // if -f then file to get
};

// make folder if not exist
static void ensure_dir(const string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) == -1) {
        if (mkdir(path.c_str(), 0777) == -1 && errno != EEXIST) {
            EXITONERROR("mkdir failed");
        }
    }
}

// get parent folder from a/b/c.txt -> a/b (empty if no slash)
static string parent_dir(const string& p) {
    size_t s = p.find_last_of('/');
    return (s == string::npos) ? "" : p.substr(0, s);
}

// parse the command line flags, set my Options
static Options parse_args(int argc, char* argv[]) {
    Options o;
    int opt;
    while ((opt = getopt(argc, argv, "p:t:e:f:cm:")) != -1) {
        if (opt == 'p') { o.person = atoi(optarg); o.have_person = true; }
        else if (opt == 't') { o.time = atof(optarg); o.have_time = true; }
        else if (opt == 'e') { o.ecg = atoi(optarg); }
        else if (opt == 'f') { o.filename = optarg; }
        else if (opt == 'c') { o.want_newchan = true; }
        else if (opt == 'm') { o.bufcap = atoi(optarg); }
    }
    return o;
}

// start server as child process, pass -m if user set buffer cap
static pid_t spawn_server(int bufcap) {
    pid_t pid = fork();
    if (pid < 0) EXITONERROR("fork");
    if (pid == 0) {
        // make server quiet (so it not mix with our stdout)
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        // build argv for exec
        std::vector<char*> sargv;
        sargv.push_back((char*)"./server");
        static string mstr;
        if (bufcap != MAX_MESSAGE) {
            sargv.push_back((char*)"-m");
            mstr = std::to_string(bufcap);   // keep string alive
            sargv.push_back((char*)mstr.c_str());
        }
        sargv.push_back(nullptr);
        execvp(sargv[0], sargv.data());
        _exit(1);
    }
    return pid; // parent: return child pid so we can wait later
}

// ask one data point (person,time,ecg) and return the double
static double request_datapoint(FIFORequestChannel& ch, int person, double t, int ecg) {
    datamsg d(person, t, ecg);
    ch.cwrite(&d, sizeof(d));
    double val = 0.0;
    ch.cread(&val, sizeof(val));
    return val;
}

// download file from server: first ask size, then loop chunks <= bufcap
static void request_file(FIFORequestChannel& ch, const string& fname, int bufcap) {
    ensure_dir("received");

    // header message (offset=0,len=0 + filename) to get total size
    filemsg fm0(0, 0);
    int len0 = sizeof(filemsg) + (int)fname.size() + 1;
    std::vector<char> head(len0);
    memcpy(head.data(), &fm0, sizeof(filemsg));
    strcpy(head.data() + sizeof(filemsg), fname.c_str());
    ch.cwrite(head.data(), len0);

    __int64_t fsize = 0;
    ch.cread(&fsize, sizeof(fsize));

    // prepare output path and make parent folder if needed
    string outpath = "received/" + fname;
    string parent = parent_dir(outpath);
    if (!parent.empty()) ensure_dir(parent);

    int fd = open(outpath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0666);
    if (fd < 0) EXITONERROR("open out");

    // reuse req buffer each loop; response buffer sized by chunk
    std::vector<char> req(sizeof(filemsg) + fname.size() + 1);
    __int64_t off = 0;
    while (off < fsize) {
        int chunk = (int)std::min<__int64_t>(bufcap, fsize - off);
        filemsg fm(off, chunk);
        memcpy(req.data(), &fm, sizeof(filemsg));
        strcpy(req.data() + sizeof(filemsg), fname.c_str());
        ch.cwrite(req.data(), (int)req.size());

        std::vector<char> rbuf(chunk);
        int n = ch.cread(rbuf.data(), chunk);
        if (n <= 0) EXITONERROR("file read");
        if (write(fd, rbuf.data(), n) < 0) EXITONERROR("file write");
        off += n;
    }
    close(fd);
}

// write first 1000 lines to received/x1.csv for that person
static void write_first_1000(FIFORequestChannel& ch, int person) {
    ensure_dir("received");
    std::ofstream ofs("received/x1.csv");
    if (!ofs) EXITONERROR("open x1.csv");

    for (int i = 0; i < 1000; ++i) {
        // step by 4ms => 0, 0.004, 0.008, ...
        int    t_ms = i * 4;
        double ti   = t_ms / 1000.0;
        double v1   = request_datapoint(ch, person, ti, 1);
        double v2   = request_datapoint(ch, person, ti, 2);
        // no header line; let default formatting match BIMDC style
        ofs << ti << "," << v1 << "," << v2 << "\n";
    }
}

int main(int argc, char* argv[]) {
    Options o = parse_args(argc, argv);       // read options
    pid_t pid = spawn_server(o.bufcap);       // run server child

    // fast path: only -c (just open/close new channel; no files)
    bool only_newchan = o.want_newchan && !o.have_person && !o.have_time && o.filename.empty();
    if (only_newchan) {
        FIFORequestChannel control("control", FIFORequestChannel::CLIENT_SIDE);

        // make new channel, then quit it, then quit control
        MESSAGE_TYPE m = NEWCHANNEL_MSG;
        control.cwrite(&m, sizeof(m));
        char namebuf[MAX_MESSAGE] = {0};
        control.cread(namebuf, sizeof(namebuf));
        FIFORequestChannel nch(string(namebuf), FIFORequestChannel::CLIENT_SIDE);

        MESSAGE_TYPE q = QUIT_MSG;
        nch.cwrite(&q, sizeof(q));
        control.cwrite(&q, sizeof(q));

        int status = 0; 
        waitpid(pid, &status, 0);
        return 0;
    }

    // normal flow: connect control, maybe switch to new channel
    FIFORequestChannel control("control", FIFORequestChannel::CLIENT_SIDE);
    FIFORequestChannel* chan = &control;
    FIFORequestChannel* newchan = nullptr;

    if (o.want_newchan) {
        MESSAGE_TYPE m = NEWCHANNEL_MSG;
        control.cwrite(&m, sizeof(m));
        char namebuf[MAX_MESSAGE] = {0};
        control.cread(namebuf, sizeof(namebuf));
        newchan = new FIFORequestChannel(string(namebuf), FIFORequestChannel::CLIENT_SIDE);
        chan = newchan; // use the new one for the work
    }

    // choose action based on flags
    if (!o.filename.empty()) {
        // file transfer
        request_file(*chan, o.filename, o.bufcap);
    } else if (o.have_time) {
        // single datapoint print (you kept verbose format)
        double val = request_datapoint(*chan, o.person, o.time, o.ecg);
        std::cout.setf(std::ios::fixed);
        std::cout << std::setprecision(3);
        std::cout << "For person " << o.person
                  << ", at time " << o.time
                  << ", the value of ecg " << o.ecg
                  << " is " << val << std::endl;
    } else if (o.have_person) {
        // first 1000 lines
        write_first_1000(*chan, o.person);
    } else {
        // nothing asked; do no-op so no side effects
    }

    // send QUIT to any open channel(s) and wait child
    MESSAGE_TYPE q = QUIT_MSG;
    if (newchan) {
        newchan->cwrite(&q, sizeof(q));
        delete newchan;
    }
    control.cwrite(&q, sizeof(q));

    int status = 0;
    waitpid(pid, &status, 0);
    return 0;
}
