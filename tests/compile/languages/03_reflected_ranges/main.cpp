#include "schema.hpp"

template<class Tag>
unsigned route(typename PublicColumn<Customer, 1, Tag>::type destination,
               typename Result<^^const Address&, Tag>::type address,
               typename Result<42u, Tag>::type owner,
               typename Description<^^Customer::destination, Tag>::type member,
               typename Description<^^Customer, Tag>::type record) {
    return destination.post§(public_column)code + address.post§(normalized)code +
           owner.acc§(numeric)ount + member.post§(from_member)code + record.acc§(from_type)ount;
}

template<class Tag>
using Trip = Endpoints<Shipment<Customer, Address>, Tag>;

template<class Tag>
bool deliver(typename Trip<Tag>::origin sender, typename Trip<Tag>::destination receiver,
             typename Trip<Tag>::final_stop last) {
    return sender.acc§(origin)ount && receiver.post§(destination)code == last.post§(last)code;
}

template<class Tag>
unsigned refund(typename Trip<Tag>::reverse trip) {
    return trip.receiver.acc§(refund)ount;
}

template<class Tag>
unsigned dispatch(typename Delivery<Dispatch, 1, Tag>::sender customer,
                  typename Delivery<Dispatch, 1, Tag>::receiver shipping,
                  typename Delivery<Dispatch, 9, Tag>::receiver fallback) {
    return customer.acc§(sender)ount + shipping.post§(receiver)code +
           fallback.acc§(fallback)ount;
}

template<class Tag>
unsigned bill(typename Contacts<Dispatch, Tag>::payer billing,
              typename Contacts<Dispatch, Tag>::destination shipping) {
    return billing.acc§(payer)ount + shipping.post§(ship_to)code;
}

template<class Tag>
using Order = Manifest<Tag, Customer, Address>;

template<class Tag>
bool matches(typename Order<Tag>::packet packet, typename Order<Tag>::recipient destination) {
    return packet.reci§(recipients)pients[1].post§(copy)code == destination.post§(recipient)code;
}

template<class Tag>
unsigned contact(typename Order<Tag>::channel channel, typename Order<Tag>::origin customer) {
    return channel.contact.post§(contact)code + customer.acc§(source)ount;
}

template<class Tag>
unsigned label(typename Reprint<Packet<Customer, Address, 2>, 3, Tag>::type extra) {
    return extra.reci§(reprinted)pients[4].post§(label)code;
}
